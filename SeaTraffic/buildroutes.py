#!/usr/bin/env python3
#
# (c) Jonathan Harris 2012-2015
# (c) Tony Wroblewski 2026
#
# Modified 22 December 2026 by Tony Wroblewski: updated for Python 3 and the current OpenStreetMap services.
#
# Build maritime routes, categorised by traffic type = [ leisure | tourist | cruise | ped/sml | ped/med | veh/sml | veh/med | veh/big | cargo | tanker ]
#
# Downloads the world's ferry routes from OpenStreetMap and writes them to routes.txt. Requires Python 3.6 or later.
#
#   buildroutes.py            download and build
#   buildroutes.py --cached   re-build from the previous download
#
# Top-level documentation: https://wiki.openstreetmap.org/wiki/Marine_navigation and https://wiki.openstreetmap.org/wiki/Ferries
#
# A route is either a single way, or a relation (type=route) that lists the ways that make up the route in order.
#
# Primary tags for ped/* and veh/* :
#   route = ferry
#   name = <name>
#   ref = <line number/route code if applicable>
#   motor_vehicle = yes|no
#   hgv = yes|no
#   motorcar = yes|no
#   foot = yes|no
# See https://wiki.openstreetmap.org/wiki/Tag:route=ferry
#
# Primary tags for tourist :
#   route = ferry
#   ferry = tourist
#
# Primary tags for cruise :
#   route = cruise
# or:
#   route = ferry
#   ferry = cruise
#
# leisure, cargo and tanker are not implemented - OpenStreetMap doesn't describe routes for these.
#

import csv
import json
import os
import re
import sys
import time
from collections import Counter, defaultdict
from math import asin, cos, radians, sin, sqrt
from urllib.parse import urlencode
from urllib.request import Request, urlopen

# https://wiki.openstreetmap.org/wiki/Overpass_API#Public_Overpass_API_instances
SERVERS = ['https://overpass.openstreetmap.fr/api/interpreter',
           'https://overpass-api.de/api/interpreter',
           'https://maps.mail.ru/osm/tools/overpass/api/interpreter']

# Servers struggle to supply the whole world in one go, so ask for it in pieces
LATS = [-90, 0, 30, 45, 55, 90]
LONS = [-180, -120, -60, 0, 60, 120, 180]
QUERY = '''[out:json][timeout:{timeout}][bbox:{bbox}];
rel[type=route][route~"^(ferry|cruise)$"]->.r;
(way[route~"^(ferry|cruise)$"]; way(r.r););
out body geom qt;
.r out body qt;'''
TIMEOUT = 120		# server and client timeout [s]
ATTEMPTS = 6		# per piece, rotating through the servers

RADIUS = 6378145	# from sim/physics/earth_radius_m

# arbitrary constants
LENGTH_CUTOFF = 50	# want to allow eg Woolwich ferry and Glastonbury-Rocky Hill
LENGTH_PED_MED = 2000	# assume foot-only access over this length is a medium-sized boat
LENGTH_VEH_MED = 2000	# assume coastal or inland (e.g. François Lake Ferry=3km)
LENGTH_VEH_BIG = 20000	# assume seagoing over 20km
LENGTH_UNK_PED = 500	# assume unspecified is foot-only under this length
LENGTH_BRANCH = 2000	# assume a branch off a route is just an alternate berth under this length
POINT_SPACING = 2	# drop points closer together than this, since the plugin stores locations as floats [m]

# plugin limits
NAME_MAX = 200		# Longest line that the plugin can read is 260 bytes on Windows [utf-8 bytes]
POINTS_MAX = 65535

DEFAULTNAME = 'Unnamed'
REF_MAX = 10		# Some people put descriptions in here


# Download #############################################################

def download(bbox):
    for attempt in range(ATTEMPTS):
        server = SERVERS[attempt % len(SERVERS)]
        try:
            query = QUERY.format(timeout=TIMEOUT, bbox='%d,%d,%d,%d' % bbox)
            request = Request(server, urlencode({'data': query}).encode(), {'User-Agent': 'buildroutes/2.0'})
            with urlopen(request, timeout=TIMEOUT) as h:
                data = json.loads(h.read().decode('utf-8'))
            if 'remark' in data:	# e.g. ran out of time or memory, in which case the results are incomplete
                raise ValueError(data['remark'])
            return data
        except (OSError, ValueError) as e:	# includes HTTP errors, timeouts and malformed JSON
            print('  %s: %s' % (server.split('/')[2], e))
            time.sleep(2 ** attempt)
    sys.exit("Can't download routes - please try again later. The existing routes have not been changed.")


def downloadall():
    elements = {}
    dates = []
    boxes = [(s, w, n, e) for s, n in zip(LATS, LATS[1:]) for w, e in zip(LONS, LONS[1:])]
    for i, bbox in enumerate(boxes):
        print('Downloading %d of %d' % (i+1, len(boxes)))
        data = download(bbox)
        dates.append(data['osm3s']['timestamp_osm_base'])
        for e in data['elements']:	# routes that cross between pieces are present in both
            elements[e['type'], e['id']] = e
    return {'date': min(dates), 'elements': [elements[k] for k in sorted(elements)]}


# Parse ################################################################

def distance(a, b):
    lat1, lon1, lat2, lon2 = map(radians, a + b)
    h = sin((lat2-lat1)/2)**2 + cos(lat1)*cos(lat2)*sin((lon2-lon1)/2)**2
    return 2 * RADIUS * asin(min(1, sqrt(h)))


def pathlength(path):
    return sum(distance(nodes[a], nodes[b]) for a, b in zip(path, path[1:]))


# https://wiki.openstreetmap.org/wiki/Key:access
def osmbool(value):
    if value is None or value in ['unknown', 'unspecified']:
        return None
    return value not in ['no', 'none', 'delivery', 'agricultural', 'forestry', 'emergency', '0']


# What a route carries. Each is True, False or None if not known.
class Access:

    KEYS = ['cruise', 'tourist', 'vehicle', 'hgv', 'car', 'foot']

    def __init__(self, tags={}):
        ferry = tags.get('ferry', '')
        self.cruise = tags.get('route') == 'cruise' or ferry.startswith('crui') or None
        self.tourist = ferry.startswith('touris') or tags.get('passenger') == 'tourism' or None
        self.vehicle = osmbool(tags.get('motor_vehicle', tags.get('vehicle')))
        self.hgv = osmbool(tags.get('hgv'))
        self.car = osmbool(tags.get('motorcar'))
        self.foot = osmbool(tags.get('foot'))
        # Also the type of road that the ferry is a continuation of
        if ferry in ['motorway', 'trunk', 'primary', 'secondary']:
            if self.hgv is None and self.vehicle is not False: self.hgv = True
        elif ferry in ['tertiary', 'unclassified', 'residential', 'service', 'track']:
            if self.hgv is None: self.hgv = False
            if self.car is None and self.vehicle is not False: self.car = True
        elif ferry in ['local', 'express_boat', 'footway', 'path', 'pedestrian', 'cycleway'] or tags.get('cargo') == 'passengers':
            if self.vehicle is None: self.vehicle = False
            if self.foot is None: self.foot = True

    # Assume that the route carries something if any part of it does
    def merge(self, others):
        for key in self.KEYS:
            values = [getattr(self, key)] + [getattr(o, key) for o in others]
            setattr(self, key, True if True in values else False if False in values else None)
        return self

    # Use other's access where we don't have our own
    def default(self, other):
        for key in self.KEYS:
            if getattr(self, key) is None: setattr(self, key, getattr(other, key))
        return self


class Way:

    def __init__(self, e):
        self.id = e['id']
        self.tags = e.get('tags', {})
        self.nodes = [n for n, g in zip(e['nodes'], e['geometry']) if g]
        for n, g in zip(e['nodes'], e['geometry']):
            if g: nodes[n] = (g['lat'], g['lon'])


class Route:

    def __init__(self, path, ways, name, access, tags={}, source=''):
        self.path = path		# Node ids
        self.ways = frozenset(ways)	# Ids of the ways that make up this route
        self.name = name
        self.access = access
        self.tags = tags
        self.source = source		# just for analysis
        self.length = pathlength(path)

    def kind(self):
        a = self.access
        if a.cruise:
            return 'cruise'
        elif a.tourist:
            return 'tourist'
        elif a.vehicle is False or (a.foot and not (a.hgv or a.car or a.vehicle)) or (a.car is False and not a.hgv):
            return self.length >= LENGTH_PED_MED and 'ped/med' or 'ped/sml'
        elif a.hgv:			# HGV explicitly allowed - don't use small ferry
            return self.length >= LENGTH_VEH_BIG and 'veh/big' or 'veh/med'
        elif a.hgv is False:		# HGV explicitly denied - don't use big ferry
            return self.length >= LENGTH_VEH_MED and 'veh/med' or 'veh/sml'
        elif self.length >= LENGTH_VEH_BIG:
            return 'veh/big'
        elif self.length >= LENGTH_VEH_MED:
            return 'veh/med'
        elif a.vehicle or a.foot is False or self.length >= LENGTH_UNK_PED:
            return 'veh/sml'
        else:
            return 'ped/sml'

    def points(self):
        points = [nodes[self.path[0]]]
        for n in self.path[1:]:
            if distance(points[-1], nodes[n]) >= POINT_SPACING: points.append(nodes[n])
        if points[-1] != nodes[self.path[-1]]:	# Always finish at the dock
            if len(points) > 1: points.pop()
            points.append(nodes[self.path[-1]])
        return points


def getname(tags):
    name = tags.get('name')
    if not name:			# Pick any language-specific name if no generic name
        name = tags.get('name:en') or next((tags[k] for k in sorted(tags) if k.startswith('name:')), None)
    if not name and tags.get('from') and tags.get('to'):
        name = '%s - %s' % (tags['from'], tags['to'])
    name = ' '.join((name or '').split()).strip(' "\'-')
    ref = ' '.join(tags.get('ref', '').split())
    if not name:
        return ref or DEFAULTNAME
    if ref and len(ref) <= REF_MAX and not re.search(r'(^|\W)%s($|\W)' % re.escape(ref), name):
        name += ' #' + ref
    return name


# Ferries that aren't running, or that aren't on open water
def usable(tags):
    return (tags.get('bridge', 'no') == 'no' and tags.get('tunnel', 'no') == 'no' and
            tags.get('disused', 'no') == 'no' and tags.get('abandoned', 'no') == 'no' and
            tags.get('railway', 'ferry') in ['ferry', 'no'])


# Relations can also list alternate berths, the piers that the ferry calls at, and the walkways to them
def navigable(member, way):
    return (not re.search('platform|stop|alternat', member['role']) and usable(way.tags) and
            (way.tags.get('route') in ['ferry', 'cruise'] or
             not any(k in way.tags for k in ['highway', 'man_made', 'public_transport', 'railway', 'building', 'area', 'leisure', 'amenity'])))


# Relations ############################################################

# Join b to the end of a, or return None if they don't meet. Either can be reversed if that's what it takes.
def join(a, b, reversible=True):
    if a[-1] == b[0]:
        return a + b[1:]
    elif a[-1] == b[-1]:
        return a + b[-2::-1]
    elif reversible and a[0] == b[0]:
        return a[::-1] + b[1:]
    elif reversible and a[0] == b[-1]:
        return b + a[1:]
    return None


# Turn a relation's ways into as few continuous paths as possible. Returns [(path, [Way])]
def joinways(members):
    chains = []
    for way in members:			# Ways should be listed in order
        joined = chains and join(chains[-1][0], way.nodes, len(chains[-1][1]) == 1)
        if joined:
            chains[-1] = (joined, chains[-1][1] + [way])
        else:
            chains.append((way.nodes, [way]))
    i = 0
    while i < len(chains):		# but often aren't
        for j in range(i+1, len(chains)):
            if set(chains[i][1]) & set(chains[j][1]): continue	# probably the return journey
            joined = join(chains[i][0], chains[j][0])
            if joined:
                chains[i] = (joined, chains[i][1] + chains[j][1])
                chains.pop(j)
                break
        else:
            i += 1
    for i, (path, used) in enumerate(chains):
        if len(path) > 2 and path == path[::-1]:	# There and back again
            chains[i] = (path[:len(path)//2+1], used)
    return chains


# There's usually a relation for each direction of travel, and sometimes for variations that don't go all the way
def removeduplicates(routes):
    routes = sorted(routes, key=lambda r: (-len(r.ways), -r.length, r.source))
    byway = defaultdict(list)
    kept = []
    for route in routes:
        for other in byway[min(route.ways)]:
            if route.ways <= other.ways and all(route.tags.get(k) == other.tags.get(k) for k in ['ref', 'operator']):
                break
        else:
            kept.append(route)
            for way in route.ways: byway[way].append(route)
    return kept


# Ways #################################################################

# Look for a single logical route that's been split into multiple ways
def mergeways(routes):
    ends = defaultdict(list)
    alive = set(routes)
    for r in routes:
        for n in {r.path[0], r.path[-1]}: ends[n].append(r)

    for n in sorted(ends):
        while True:
            # Three or more routes of the same name meet at a dock, or are branches of the same route. Leave them be.
            byname = defaultdict(list)
            for r in ends[n]:
                if r.path[0] != r.path[-1]: byname[r.name].append(r)
            pair = next((byname[k] for k in sorted(byname) if len(byname[k]) == 2 and
                         {byname[k][0].path[0], byname[k][0].path[-1]} != {byname[k][1].path[0], byname[k][1].path[-1]}), None)
            if not pair: break
            a, b = pair
            merged = Route(join(a.path if a.path[-1] == n else a.path[::-1], b.path),
                           a.ways | b.ways, a.name, a.access.merge([b.access]), a.tags, a.source + ' ' + b.source)
            for r in pair:
                alive.discard(r)
                for m in {r.path[0], r.path[-1]}: ends[m].remove(r)
            alive.add(merged)
            for m in {merged.path[0], merged.path[-1]}: ends[m].append(merged)
            stats['merged ways'] += 1
    return sorted(alive, key=lambda r: r.source)


# Look for branches that leave the middle of a longer route of the same name - we don't want ships to turn round in the
# middle of the sea. Short branches are probably an alternate course or berth - e.g. Calais - so just discard them.
# Otherwise continue along the longer route to its furthest dock.
def fixbranches(routes):
    interior = defaultdict(list)
    kept = []
    for r in sorted(routes, key=lambda r: (-r.length, r.source)):
        mains = [next((o for o in interior[n] if o.name == r.name), None) for n in (r.path[0], r.path[-1])]
        if any(mains) and r.length < LENGTH_BRANCH:
            stats['short branches discarded'] += 1
            continue
        path = r.path
        if any(mains): stats['branches extended'] += 1
        for main in mains[::-1]:		# Do the last node, then turn round and do the first
            if main:
                i = main.path.index(path[-1])
                sides = [main.path[i::-1], main.path[i:]]
                if path[0] in main.path:	# Leaves and rejoins - don't go back past where we left
                    sides = [side for side in sides if path[0] not in side] or sides
                path = path + max(sides, key=pathlength)[1:]
            path = path[::-1]
        r = Route(path, r.ways, r.name, r.access, r.tags, r.source)
        for n in r.path[1:-1]: interior[n].append(r)
        kept.append(r)
    return kept


# main #################################################################

os.chdir(os.path.dirname(os.path.abspath(__file__)))
if '--cached' in sys.argv[1:]:
    with open('routes.osm', encoding='utf-8') as h: data = json.load(h)
else:
    data = downloadall()
    with open('routes.osm', 'w', encoding='utf-8') as h: json.dump(data, h)

stats = Counter()
nodes = {}		# (lat, lon) by node id
ways = {}		# Way by id
for e in data['elements']:
    if e['type'] == 'way': ways[e['id']] = Way(e)

# Routes from relations
relations = []
for e in data['elements']:
    if e['type'] != 'relation' or not usable(e['tags']): continue
    stats['relations'] += 1
    members = [ways[m['ref']] for m in e['members']
               if m['type'] == 'way' and m['ref'] in ways and navigable(m, ways[m['ref']]) and len(ways[m['ref']].nodes) > 1]
    for path, used in joinways(members):
        access = Access(e['tags']).default(Access().merge([Access(w.tags) for w in used]))
        relations.append(Route(path, [w.id for w in used], getname(e['tags']), access, e['tags'], 'r%d' % e['id']))
stats['paths from relations'] = len(relations)
relations = removeduplicates(relations)
stats['paths after removing duplicates'] = len(relations)
used = set().union(*(r.ways for r in relations))
used.update(m['ref'] for e in data['elements'] if e['type'] == 'relation' for m in e['members'] if 'alternat' in m['role'])

# Routes from ways that aren't part of a relation
singles = []
for way in ways.values():
    if way.tags.get('route') not in ['ferry', 'cruise']: continue
    stats['ways'] += 1
    if way.id in used:
        stats['ways in relations'] += 1
    elif usable(way.tags) and len(way.nodes) > 1:
        route = Route(way.nodes, [way.id], getname(way.tags), Access(way.tags), way.tags, 'w%d' % way.id)
        if way.nodes[0] == way.nodes[-1] and not (route.access.cruise or route.access.hgv or route.access.car or route.access.vehicle):
            route.access.tourist = True		# Assume loops are tourist boats
        singles.append(route)
joined = fixbranches(relations + mergeways(singles))

routes = [r for r in joined if r.length >= LENGTH_CUTOFF]
stats['too small'] = len(joined) - len(routes)
stats['routes'] = len(routes)
if not routes: sys.exit('No routes found. The existing routes have not been changed.')
for k, v in stats.items(): print('%6d %s' % (v, k))


# Output ###############################################################

routes.sort(key=lambda r: (r.name, r.source, r.path))

with open('routes.csv', 'w', encoding='utf-8-sig', newline='') as h:	# for analysis
    writer = csv.writer(h)
    writer.writerow(['kind', 'name', 'length', 'source'] + Access.KEYS)
    for r in routes:
        writer.writerow([r.kind(), r.name, int(r.length), r.source] + [getattr(r.access, k) for k in Access.KEYS])

with open('routes.txt.new', 'w', encoding='utf-8-sig', newline='\n') as h:	# start with BOM to signify this is utf-8
    h.write('# OSM export %s\n# Map data \u00A9 OpenStreetMap contributors - https://www.openstreetmap.org/copyright, licensed under ODbL - https://opendatacommons.org/licenses/odbl/\n\n' % data['date'])
    for r in routes:
        points = r.points()
        assert 2 <= len(points) <= POINTS_MAX, r.source
        h.write('%s\t%s\n' % (r.kind(), r.name.encode('utf-8')[:NAME_MAX].decode('utf-8', 'ignore')))
        for p in points: h.write('%11.7f %12.7f\n' % p)
        h.write('\n')
os.replace('routes.txt.new', 'routes.txt')
