/*
 * SeaTraffic
 *
 * (c) Jonathan Harris 2012
 * (c) Tony Wroblewski 2026
 *
 * Modified 22 December 2026 by Tony Wroblewski: updated for X-Plane 12, live ships.
 *
 */

#include "seatraffic.h"

#if IBM
BOOL APIENTRY DllMain(HANDLE hModule, DWORD ul_reason, LPVOID lpReserved)
{ return TRUE; }
#endif


/* Globals */
static char syspath[PATH_MAX], mypath[PATH_MAX], *relpath;

/* Ship types. Order must match ship_kind_t enum */
const ship_t ships[ship_kind_count] =
{
    /* speed [m/s], semilen [m], token */
    {  2,  8, "leisure" },	/*  ~4   knots */
    {  3, 15, "tourist" },	/*  ~6   knots */
    { 12, 80, "cruise"  },	/* ~23.5 knots */
    { 11, 11, "ped/sml" },	/* ~21.5 knots */
    { 16, 21, "ped/med" },	/* ~31   knots */
    {  5, 11, "veh/sml" },	/*  ~9.5 knots */
    {  6, 30, "veh/med" },	/* ~11.5 knots */
    { 10, 76, "veh/big" },	/* ~19.5 knots */
    {  8, 95, "cargo"   },	/* ~15.5 knots */
    {  8,125, "tanker"  },	/* ~15.5 knots */
    {  3,  6, "sail"    },	/*  ~6   knots */
    {  5, 10, "work"    },	/*  ~9.5 knots */
};


static XPLMDataRef ref_view_x, ref_view_y, ref_view_z, ref_view_h;
static XPLMDataRef ref_plane_lat, ref_plane_lon, ref_monotonic, ref_renopt=0;
static XPLMFlightLoopID flight_loop=NULL;
static int need_recalc=1;
static tile_t current_tile={0,0};
static int active_n=0;
static int active_max = ACTIVE_DEFAULT;
static active_route_t *active_routes = NULL;
static XPLMMenuID menu = NULL;
static int menu_live, menu_status, menu_credit;	/* menu items */
#ifdef DO_LOCAL_MAP
static XPLMMapLayerID map_layer = NULL;
#endif
#ifdef DO_ACTIVE_LIST
static XPLMWindowID windowId = NULL;
static int drawtime, drawmax;		/* clock time taken in last main loop [us] */
# if IBM
static __int64 ticks_per_sec;
# endif
#endif


static inline int inrange(tile_t tile, loc_t loc)
{
    return ((abs(tile.south - (int) floorf(loc.lat)) <= TILE_RANGE) &&
            (abs(tile.west  - (int) floorf(loc.lon)) <= TILE_RANGE));
}


/* Great circle distance, using Haversine formula. http://mathforum.org/library/drmath/view/51879.html */
static float distanceto(loc_t a, loc_t b)
{
    float slat=sinf((b.lat-a.lat) * (float) (M_PI/360));
    float slon=sinf((b.lon-a.lon) * (float) (M_PI/360));
    float aa=slat*slat + cosf(a.lat * (float) (M_PI/180)) * cosf(b.lat * (float) (M_PI/180)) * slon*slon;
    return RADIUS*2 * atan2f(sqrtf(aa), sqrtf(1-aa));
}


/* Bearing of b from a [radians] http://mathforum.org/library/drmath/view/55417.html */
static float headingto(loc_t a, loc_t b)
{
    float lat1=(a.lat * (float) (M_PI/180));
    float lon1=(a.lon * (float) (M_PI/180));
    float lat2=(b.lat * (float) (M_PI/180));
    float lon2=(b.lon * (float) (M_PI/180));
    float clat2=cosf(lat2);
    return fmodf(atan2f(sinf(lon2-lon1)*clat2, cosf(lat1)*sinf(lat2)-sinf(lat1)*clat2*cosf(lon2-lon1)), (float) (M_PI*2));
}


/* Location distance d along heading h from a [degrees]. Assumes d < circumference/4. http://williams.best.vwh.net/avform.htm#LL */
static void displaced(loc_t a, double h, double d, dloc_t *b)
{
    double lat1=((double) a.lat * M_PI/180);
    double lon1=((double) a.lon * M_PI/180);
    double clat1=cos(lat1);
    double dang=(d/(double)RADIUS);
    double sang=sin(dang);
    b->lat=asin(sin(lat1)*cos(dang)+clat1*sang*cos(h)) * (180*M_1_PI);
    b->lon=(fmod(lon1+asin(sin(h)*sang/clat1)+M_PI, M_PI*2.0) - M_PI) * (180*M_1_PI);
}


/* is this location within distance of the active routes */
static int tooclose(active_route_t *active_routes, loc_t loc, int distance)
{
    active_route_t *active_route = active_routes;
    while (active_route)
    {
        loc_t other;
        if (active_route->new_node)
        {
            /* location hasn't been calculated yet, just use its current node's location */
            other.lat = active_route->route->path[active_route->last_node].lat;
            other.lon = active_route->route->path[active_route->last_node].lon;
        }
        else
        {
            other.lat = active_route->loc.lat;
            other.lon = active_route->loc.lon;
        }
        if (distanceto(loc, other) <= distance) { return 1; }
        active_route = active_route -> next;
    }
    return 0;
}


/* Remove nth active route */
static void retire(int n)
{
    active_route_t *a = active_route_get(active_routes, n);
    ship_hide(&a->drawn);
    XPLMDestroyProbe(a->ref_probe);
    active_route_pop(&active_routes, n);
    active_n--;
}


/* Adjust active routes */
static void recalc(void)
{
    int active_i, i, j;
    int candidate_n=0;
    route_list_t *candidates=NULL;
    active_route_t *a;

    need_recalc=0;

    /* Retire routes that have gone out of range */
    active_i=0;
    a=active_routes;
    while (active_i<active_n)
    {
        if (!inrange(current_tile, a->route->path[a->last_node]))	/* FIXME: Should check on current position, not last_node */
        {
            retire(active_i);
            a=active_route_get(active_routes, active_i);		/* get pointer to next item */
        }
        else
        {
            a=a->next;
            active_i++;
        }
    }

    /* Or if rendering options have changed */
    while (active_n > active_max)
    {
        retire(rand() % active_n);	/* retire a random route */
    }

    if (active_n >= active_max) { return; }	/* We have enough routes */

    /* Locate candidate routes */
    for (i=current_tile.south-TILE_RANGE; i<=current_tile.south+TILE_RANGE; i++)
        for (j=current_tile.west-TILE_RANGE; j<=current_tile.west+TILE_RANGE; j++)
        {
            route_list_t *route_list=getroutesbytile(i,j);
            while (route_list)
            {
                /* Check it's neither already active nor already a candidate from an adjacent tile */
                if (!active_route_get_byroute(active_routes, route_list->route) &&
                    !route_list_get_byroute(candidates, route_list->route) &&
                    route_list_add(&candidates, route_list->route))
                {
                    candidate_n++;
                }
                route_list=route_list->next;
            }
        }

    /* Pick new active routes from candidates */
    if (candidate_n)
    {
        float now=XPLMGetDataf(ref_monotonic);

        while ((active_n < active_max) && candidate_n)
        {
            ship_models_t *models;
            route_t *newroute = route_list_pop(&candidates, rand() % candidate_n--);
            if (!(a = active_route_add(&active_routes))) { break; }	/* Alloc failure! */
            active_n++;
            a->ship=&ships[newroute->ship_kind];
            a->route=newroute;
            a->altmsl=0;
            a->ref_probe=XPLMCreateProbe(xplm_ProbeY);

            /* Find a starting node */
            if (inrange(current_tile, newroute->path[0]) && !tooclose(active_routes->next, newroute->path[0], SHIP_SPACING * a->ship->semilen))
            {
                /* Start of path */
                a->direction=1;
                a->last_node=0;
                a->last_time=now-(a->ship->semilen/a->ship->speed);	/* Move ship away from the dock */
            }
            else if (inrange(current_tile, newroute->path[newroute->pathlen-1]) && !tooclose(active_routes->next, newroute->path[newroute->pathlen-1], SHIP_SPACING * a->ship->semilen))
            {
                /* End of path */
                a->direction=-1;
                a->last_node=newroute->pathlen-1;
                a->last_time=now-(a->ship->semilen/a->ship->speed);	/* Move ship away from the dock */
            }
            else
            {
                a->direction=0;
                for (i=1; i<newroute->pathlen-1; i++)
                    if (inrange(current_tile, newroute->path[i]) && !tooclose(active_routes->next, newroute->path[i], SHIP_SPACING * a->ship->semilen))
                    {
                        /* First node in range */
                        a->direction=1;
                        a->last_node=i;
                        a->last_time=now;
                        break;
                    }
                if (!a->direction)
                {
                    /* Found nothing suitable! Look again, and just shove the ship along its path */
                    a->last_time = now - (SHIP_SPACING * a->ship->semilen / a->ship->speed);
                    if (inrange(current_tile, newroute->path[0]))
                    {
                        /* Start of path */
                        a->direction=1;
                        a->last_node=0;
                    }
                    else if (inrange(current_tile, newroute->path[newroute->pathlen-1]))
                    {
                        /* End of path */
                        a->direction=-1;
                        a->last_node=newroute->pathlen-1;
                    }
                    else
                    {
                        for (i=1; i<newroute->pathlen-1; i++)
                            if (inrange(current_tile, newroute->path[i]))
                            {
                                /* First node in range */
                                a->direction=1;
                                a->last_node=i;
                                break;
                            }
                    }
                }
            }

            /* Choose ship model based on starting node's tile */
            models = models_for_tile((int) floorf(newroute->path[a->last_node].lat), (int) floorf(newroute->path[a->last_node].lon)) + a->route->ship_kind;
            ship_init(&a->drawn, models->objs[rand() % models->obj_n]);

            a->new_node=1;		/* Tell updateships() to calculate state */
            a->next_time = a->last_time + distanceto(newroute->path[a->last_node], newroute->path[a->last_node+a->direction]) / a->ship->speed;
        }
        active_route_sort(&active_routes, active_n);	/* Sort active routes by object name for more efficient drawing */
    }
    route_list_free(&candidates);
}


/* Work out where the ships are now */
static void updateships(void)
{
    static float next_hdg_update=0.0f;

    tile_t new_tile;
    float now;
    int do_hdg_update, active_i;
    XPLMProbeInfo_t probeinfo;
    active_route_t *a;

    /* If we've shifted tile (which can happen without an airport or scenery re-load) then recalculate active routes */
    new_tile.south=(int) floor(XPLMGetDatad(ref_plane_lat));
    new_tile.west=(int) floor(XPLMGetDatad(ref_plane_lon));
    if (need_recalc || (new_tile.south!=current_tile.south) || (new_tile.west!=current_tile.west))
    {
        current_tile.south=new_tile.south;
        current_tile.west=new_tile.west;
        recalc();
    }

    if (active_n==0) { return; }	/* Nothing to do */

    probeinfo.structSize = sizeof(XPLMProbeInfo_t);

    /* Headings change slowly. Reduce time in this function by updating them only periodically */
    now = XPLMGetDataf(ref_monotonic);
    do_hdg_update = (now>=next_hdg_update);
    if (do_hdg_update)
    {
        next_hdg_update=now+HDG_HOLD_TIME;
#ifdef DO_ACTIVE_LIST
        drawmax=0;			/* This iteration is a good time to reset max draw timer */
#endif
    }

    /* Move ships */
    active_i=0;
    a=active_routes;
    while (active_i<active_n)
    {
        double x, y, z;			/* OpenGL coords */
        route_t *route=a->route;

        if (now >= a->next_time && !a->new_node)	/* New routes need their initial state calculated first */
        {
            /* Time for next node */
            a->last_node+=a->direction;
            if ((a->last_node < 0) || (a->last_node >= route->pathlen))
            {
                /* Already was at end of route - turn it round */
                a->new_node=1;
                a->direction*=-1;					/* reverse */
                a->last_node+=a->direction;
                a->last_time=now-(a->ship->semilen/a->ship->speed);	/* Move ship away from the dock */
            }
            else if (!inrange(current_tile, a->route->path[a->last_node]))
            {
                /* No longer in range - kill it off on next callback */
                need_recalc=1;
                a=a->next;
                active_i++;
                continue;
            }
            else
            {
                /* Next node */
                if ((a->last_node == 0) || (a->last_node == route->pathlen-1))
                {
                    /* Just hit end of route */
                    XPLMProbeResult result;
                    a->last_time=now;
                    a->next_time=now+LINGER_TIME;
                    /* Keep previous location and heading - don't set new_node flag. But since we'll be here a while do update alt. */
                    XPLMWorldToLocal(a->loc.lat, a->loc.lon, 0.0, &x, &y, &z);
                    probeinfo.locationY=y;	/* If probe fails set altmsl=0 */
                    result=XPLMProbeTerrainXYZ(a->ref_probe, x, y, z, &probeinfo);
                    assert (result==xplm_ProbeHitTerrain);
                    a->altmsl=(double) probeinfo.locationY - y;
                }
                else
                {
                    /* Progress to next node on route */
                    a->new_node=1;
                    a->last_time=now;
                }
            }
        }
        else if ((a->last_node+a->direction < 0) || (a->last_node+a->direction >= route->pathlen))
        {
            /* Ship is lingering at end of route - re-use location and drawinfo heading from last time */
        }
        else
        {
            /* Common case: Not time for a new node so so update ship position along path */
            displaced(route->path[a->last_node], a->last_hdg, a->ship->semilen + (now-a->last_time)*a->ship->speed, &(a->loc));
            if (do_hdg_update && (a->next_time-now > HDG_HOLD_TIME))	/* Don't update heading when approaching next node to prevent squirreliness */
            {
                loc_t loc={a->loc.lat, a->loc.lon};	/* Down to float */
                a->drawn.drawinfo.heading=headingto(loc, route->path[a->last_node+a->direction]) * (float) (180*M_1_PI);
            }
        }

        if (a->new_node)	/* May be set above or, for new routes, in recalc() */
        {
            /* Update state after ship visits new node. Assumes last_node and last_time already updated. */
            a->last_hdg = headingto(a->route->path[a->last_node], a->route->path[a->last_node+a->direction]);
            a->drawn.drawinfo.heading=a->last_hdg * (float) (180*M_1_PI);
            displaced(route->path[a->last_node], a->last_hdg, a->ship->semilen + (now-a->last_time)*a->ship->speed, &(a->loc));
            a->next_time = a->last_time + distanceto(route->path[a->last_node], route->path[a->last_node+a->direction]) / a->ship->speed;
            if ((a->last_node+a->direction == 0) || (a->last_node+a->direction == route->pathlen-1))
            {
                /* Next node is last node */
                a->next_time-=(a->ship->semilen/a->ship->speed);	/* Stop ship before it crashes into dock */
            }
        }

        /* Update altitiude at same time as heading */
        if (do_hdg_update || a->new_node)				/* New node implies altitude update needed */
        {
            /* Not all routes are at sea level, so need a way of determining altitude but without probing every cycle.
             * Should probably probe twice - http://forums.x-plane.org/index.php?showtopic=38688&st=20#entry566469 */
            XPLMProbeResult result;
            XPLMWorldToLocal(a->loc.lat, a->loc.lon, 0.0, &x, &y, &z);
            probeinfo.locationY=y;	/* If probe fails set altmsl=0 */
            result=XPLMProbeTerrainXYZ(a->ref_probe, x, y, z, &probeinfo);
            assert (result==xplm_ProbeHitTerrain);
            a->altmsl=(double) probeinfo.locationY - y;
        }

        /* In local co-ordinates for drawing */
        XPLMWorldToLocal(a->loc.lat, a->loc.lon, a->altmsl, &x, &y, &z);
        a->drawn.drawinfo.x=x; a->drawn.drawinfo.y=y; a->drawn.drawinfo.z=z;	/* double -> float */

        a->new_node=0;
        a=a->next;
        active_i++;
    }
}


static void readrenopt(void)
{
    if (ref_renopt)
    {
        int new_active_max = XPLMGetDatai(ref_renopt) * RENDERING_SCALE;
        if (new_active_max > ACTIVE_MAX) { new_active_max = ACTIVE_MAX; }
        if (active_max != new_active_max)
        {
            active_max = new_active_max;
            need_recalc = 1;
        }
    }
}


/* Convert path to posix style in-place */
static void posixify(char *path)
{
#if IBM
    char *c;
    for (c=path; *c; c++) if (*c=='\\') *c='/';
#endif
}


/* Strip last component from path, leaving trailing slash */
static int parentdir(char *path)
{
    size_t len = strlen(path);
    char *c;
    if (len && path[len-1]=='/') { path[len-1]='\0'; }
    if (!(c=strrchr(path, '/'))) { return 0; }
    *(c+1)='\0';
    return -1;
}


/* Path of our preferences file */
static int prefspath(char *path, size_t size)
{
    char buffer[PATH_MAX] = "";
    XPLMGetPrefsPath(buffer);	/* Path of a file in the preferences folder */
    posixify(buffer);
    if (!parentdir(buffer)) { return 0; }
    snprintf(path, size, "%sSeaTraffic.prf", buffer);
    return -1;
}


/* Did the user want live ships? */
static int readprefs(void)
{
    char buffer[PATH_MAX];
    int live = 1;
    FILE *h;

    if (prefspath(buffer, sizeof(buffer)) && (h = fopen(buffer, "r")))
    {
        while (fgets(buffer, sizeof(buffer), h)) { sscanf(buffer, "live_ships %d", &live); }
        fclose(h);
    }
    return live;
}


static void writeprefs(int live)
{
    char buffer[PATH_MAX];
    FILE *h;

    if (prefspath(buffer, sizeof(buffer)) && (h = fopen(buffer, "w")))
    {
        fprintf(h, "live_ships %d\n", live);
        fclose(h);
    }
    else
    {
        XPLMDebugString("SeaTraffic: Can't write preferences file\n");
    }
}


static void enablelive(int live)
{
    live = live_enable(live);
    XPLMCheckMenuItem(menu, menu_live, live ? xplm_Menu_Checked : xplm_Menu_Unchecked);
}


static void menuhandler(void *inMenuRef, void *inItemRef)
{
    XPLMMenuCheck checked = xplm_Menu_NoCheck;

    if (inItemRef != &menu_live) { return; }
    XPLMCheckMenuItemState(menu, menu_live, &checked);
    enablelive(checked != xplm_Menu_Checked);
    writeprefs(checked != xplm_Menu_Checked);
}


static void createmenu(void)
{
    XPLMMenuID plugins = XPLMFindPluginsMenu();

    menu = XPLMCreateMenu("Sea Traffic", plugins, XPLMAppendMenuItem(plugins, "Sea Traffic", NULL, 0), menuhandler, NULL);
    menu_live = XPLMAppendMenuItem(menu, "Show live ships", &menu_live, 0);
    XPLMAppendMenuSeparator(menu);
    menu_status = XPLMAppendMenuItem(menu, "Showing ferry routes", NULL, 0);
    XPLMEnableMenuItem(menu, menu_status, 0);
    menu_credit = -1;		/* Added when we know who to credit */
}


/* Tell the user what's going on */
static void updatemenu(void)
{
    static char status[128], credit[AIS_CREDIT_MAX + 32];
    char buffer[sizeof(credit)];

    live_status(buffer, sizeof(status));
    if (strcmp(buffer, status))
    {
        strcpy(status, buffer);
        XPLMSetMenuItemName(menu, menu_status, status, 0);
    }

    if (*live_credit())
    {
        snprintf(buffer, sizeof(buffer), "Ship positions from %s", live_credit());
        if (menu_credit < 0)
        {
            menu_credit = XPLMAppendMenuItem(menu, buffer, NULL, 0);
            XPLMEnableMenuItem(menu, menu_credit, 0);
        }
        else if (strcmp(buffer, credit))
        {
            XPLMSetMenuItemName(menu, menu_credit, buffer, 0);
        }
        strcpy(credit, buffer);
    }
}


/* One-time setup. Deferred until the sim is running so that the scenery library has been scanned. */
static int init(void)
{
    if (!models_init(syspath, relpath)) { return 0; }
    draw_init(relpath);

    ref_renopt = XPLMFindDataRef("sim/private/controls/reno/draw_objs_06");
    readrenopt();
    enablelive(readprefs());
    return -1;
}


/* XPLMCreateFlightLoop callback */
static float flightloop(float inElapsedSinceLastCall, float inElapsedTimeSinceLastFlightLoop, int inCounter, void *inRefcon)
{
    static int done_init=0;
    static float next_menu=0;
    active_route_t *a;
    dloc_t plane;
    float view_x, view_z, now;
    live_state_t live;
#ifdef DO_ACTIVE_LIST
# if IBM
    __int64 t1, t2;
    QueryPerformanceCounter((LARGE_INTEGER *) &t1);	/* start */
# else
    struct timeval t1, t2;
    gettimeofday(&t1, NULL);		/* start */
# endif
#endif

    if (!done_init)
    {
        if (!init())
        {
            XPLMSetMenuItemName(menu, menu_status, "Can't start - see Log.txt", 0);
            return 0;		/* Reason is in Log.txt. Don't call again. */
        }
        done_init = 1;
    }

    view_x=XPLMGetDataf(ref_view_x);
    view_z=XPLMGetDataf(ref_view_z);

    plane.lat = XPLMGetDatad(ref_plane_lat);
    plane.lon = XPLMGetDatad(ref_plane_lon);
    live = live_update(plane, view_x, view_z, active_max);
    if (live == live_ok || live == live_waiting)
    {
        /* Live ships replace those on ferry routes */
        while (active_n) { retire(active_n-1); }
        need_recalc = 1;	/* For when we next need ferry routes */
    }
    else
    {
        updateships();
    }

    now=XPLMGetDataf(ref_monotonic);
    if (now >= next_menu)
    {
        next_menu = now+1;
        updatemenu();
    }

    for (a=active_routes; a; a=a->next)
    {
        int moving = (a->last_node+a->direction >= 0) && (a->last_node+a->direction < a->route->pathlen);	/* not lingering */
        ship_draw(&a->drawn, a->ship->semilen, moving, moving && a->ship->speed >= WAKE_MINSPEED, view_x, view_z);
    }

#ifdef DO_ACTIVE_LIST
# if IBM
    QueryPerformanceCounter((LARGE_INTEGER *) &t2);	/* stop */
    drawtime = ((t2 - t1) * 1000000) / ticks_per_sec;
# else
    gettimeofday(&t2, NULL);		/* stop */
    drawtime = (t2.tv_sec-t1.tv_sec) * 1000000 + t2.tv_usec - t1.tv_usec;
# endif
    if (drawtime>drawmax) { drawmax=drawtime; }
#endif
    return -1;	/* Every frame */
}


#ifdef DO_LOCAL_MAP
/* Ships are arrowheads pointing along their heading */
static void drawarrow(XPLMMapProjectionID projection, dloc_t loc, float heading, float size)
{
    float x, y, hdg, s, c;

    XPLMMapProject(projection, loc.lat, loc.lon, &x, &y);
    hdg = (heading + XPLMMapGetNorthHeading(projection, x, y)) * (float) (M_PI/180);
    s = sinf(hdg) * size;
    c = cosf(hdg) * size;
    glVertex2f(x + s,          y + c);
    glVertex2f(x - s + c*0.6f, y - c - s*0.6f);
    glVertex2f(x - s - c*0.6f, y - c + s*0.6f);
}


/* Draw routes and ships in X-Plane's map */
static void drawmap(XPLMMapLayerID inLayer, const float *inMapBoundsLeftTopRightBottom, float zoomRatio, float mapUnitsPerUserInterfaceUnit, XPLMMapStyle mapStyle, XPLMMapProjectionID projection, void *inRefcon)
{
    const float size = MAP_ICON_SIZE * mapUnitsPerUserInterfaceUnit;
    const live_ship_t *live;
    active_route_t *a;
    route_list_t *route_list;
    int i, j, live_n;

    live = live_ships(&live_n);

    XPLMSetGraphicsState(0, 0, 0,   0, 0,   0, 0);
    glColor3f(0,0,0.25);
    if (!live_n)	/* Live ships don't follow our routes */
        for (i=current_tile.south-TILE_RANGE; i<=current_tile.south+TILE_RANGE; i++)
            for (j=current_tile.west-TILE_RANGE; j<=current_tile.west+TILE_RANGE; j++)
                for (route_list=getroutesbytile(i,j); route_list; route_list=route_list->next)
                {
                    route_t *route=route_list->route;
                    int k;

                    glBegin(GL_LINE_STRIP);
                    for (k=0; k<route->pathlen; k++)
                    {
                        float x, y;
                        XPLMMapProject(projection, route->path[k].lat, route->path[k].lon, &x, &y);
                        glVertex2f(x,y);
                    }
                    glEnd();
                }

    glBegin(GL_TRIANGLES);
    for (a=active_routes; a; a=a->next) { drawarrow(projection, a->loc, a->drawn.drawinfo.heading, size); }
    for (i=0; i<live_n; i++)
    {
        dloc_t loc;
        float heading;
        live_locate(live+i, &loc, &heading);
        drawarrow(projection, loc, heading, live_moving(live+i) ? size : size/2);
    }
    glEnd();
}


/* Label ships in X-Plane's map */
static void labelmap(XPLMMapLayerID inLayer, const float *inMapBoundsLeftTopRightBottom, float zoomRatio, float mapUnitsPerUserInterfaceUnit, XPLMMapStyle mapStyle, XPLMMapProjectionID projection, void *inRefcon)
{
    const float offset = 2 * MAP_ICON_SIZE * mapUnitsPerUserInterfaceUnit;
    const live_ship_t *live;
    active_route_t *a;
    int i, live_n;
    float x = (inMapBoundsLeftTopRightBottom[0] + inMapBoundsLeftTopRightBottom[2]) / 2;
    float y = (inMapBoundsLeftTopRightBottom[1] + inMapBoundsLeftTopRightBottom[3]) / 2;
    float metre = XPLMMapScaleMeter(projection, x, y);

    live = live_ships(&live_n);
    if (live_n)
        XPLMDrawMapLabel(inLayer, live_credit(), x, inMapBoundsLeftTopRightBottom[3] + offset, xplm_MapOrientation_UI, 0);

    if (mapUnitsPerUserInterfaceUnit > MAP_LABEL_SCALE * metre) { return; }	/* Would be an unreadable jumble */

    for (a=active_routes; a; a=a->next)
    {
        XPLMMapProject(projection, a->loc.lat, a->loc.lon, &x, &y);
        XPLMDrawMapLabel(inLayer, a->route->name, x, y - offset, xplm_MapOrientation_UI, 0);
    }
    for (i=0; i<live_n; i++)
    {
        const ais_t *ais = &live[i].ais;
        char label[64];
        dloc_t loc;
        float heading;

        if (!*ais->name) { continue; }
        live_locate(live+i, &loc, &heading);
        XPLMMapProject(projection, loc.lat, loc.lon, &x, &y);
        if (x < inMapBoundsLeftTopRightBottom[0] || x > inMapBoundsLeftTopRightBottom[2] ||
            y > inMapBoundsLeftTopRightBottom[1] || y < inMapBoundsLeftTopRightBottom[3]) { continue; }
        if (live_moving(live+i))
            snprintf(label, sizeof(label), "%s %.0f kt", ais->name, ais->speed * (3600.0/1852));
        else
            snprintf(label, sizeof(label), "%s", ais->name);
        XPLMDrawMapLabel(inLayer, label, x, y - offset, xplm_MapOrientation_UI, 0);
    }
}


static void mapdeleted(XPLMMapLayerID inLayer, void *inRefcon)
{
    if (inLayer == map_layer) { map_layer = NULL; }
}


/* Add our layer to X-Plane's map */
static void mapcreated(const char *mapIdentifier, void *inRefcon)
{
    XPLMCreateMapLayer_t params = { 0 };

    if (map_layer || strcmp(mapIdentifier, XPLM_MAP_USER_INTERFACE)) { return; }

    params.structSize = sizeof(params);
    params.mapToCreateLayerIn = XPLM_MAP_USER_INTERFACE;
    params.layerType = xplm_MapLayer_Markings;
    params.willBeDeletedCallback = mapdeleted;
    params.drawCallback = drawmap;
    params.labelCallback = labelmap;
    params.showUiToggle = 1;
    params.layerName = "Sea Traffic";
    map_layer = XPLMCreateMapLayer(&params);
}
#endif	/* DO_LOCAL_MAP */


#ifdef DO_ACTIVE_LIST
static void drawdebug(XPLMWindowID inWindowID, void *inRefcon)
{
    char buf[256];
    int top, bottom;
    static int left=10, right=310;
    float width, width1;
    float color[] = { 1.0, 1.0, 1.0 };	/* RGB White */
    float now=XPLMGetDataf(ref_monotonic);

    active_route_t *a=active_routes;

    XPLMGetScreenSize(NULL, &top);
    top-=20;	/* leave room for X-Plane's menubar */
    bottom=top-40-60*active_route_length(active_routes);
    XPLMSetWindowGeometry(inWindowID, left, top, right, bottom);
    XPLMDrawTranslucentDarkBox(left, top, right, bottom);

    sprintf(buf, "Tile: %+3d,%+4d Active: %2d      Now:  %7.1f", current_tile.south, current_tile.west, active_n, now);
    XPLMDrawString(color, left + 5, top - 10, buf, 0, xplmFont_Basic);
    sprintf(buf, "View: %10.3f,%10.3f,%10.3f %6.1f\xC2\xB0", XPLMGetDataf(ref_view_x), XPLMGetDataf(ref_view_y), XPLMGetDataf(ref_view_z), XPLMGetDataf(ref_view_h));
    XPLMDrawString(color, left + 5, top - 20, buf, 0, xplmFont_Basic);
    width=XPLMMeasureString(xplmFont_Basic, buf, strlen(buf));
    sprintf(buf, "Draw: %4d Max: %4d", drawtime, drawmax);
    XPLMDrawString(color, left + 5, top - 30, buf, 0, xplmFont_Basic);
    top-=40;

    while (a!=NULL)
    {
        sprintf(buf, "%s: %s", ships[a->route->ship_kind].token, a->route->name);
        XPLMDrawString(color, left + 5, top - 10, buf, 0, xplmFont_Basic);
        width1=XPLMMeasureString(xplmFont_Basic, buf, strlen(buf));
        if (width1>width) { width=width1; }
        sprintf(buf, "Path: %3d/%3d %+d Last: %7.1f Next: %7.1f", a->last_node, a->route->pathlen, a->direction, a->last_time, a->next_time);
        XPLMDrawString(color, left + 5, top - 20, buf, 0, xplmFont_Basic);
        width1=XPLMMeasureString(xplmFont_Basic, buf, strlen(buf));
        if (width1>width) { width=width1; }
        sprintf(buf, "Last: %11.7f,%12.7f %6.1f\xC2\xB0", a->route->path[a->last_node].lat, a->route->path[a->last_node].lon, a->last_hdg * 180.0*M_1_PI);
        XPLMDrawString(color, left + 5, top - 30, buf, 0, xplmFont_Basic);
        sprintf(buf, "Now:  %11.7f,%12.7f %7.1f", a->loc.lat, a->loc.lon, a->altmsl);
        XPLMDrawString(color, left + 5, top - 40, buf, 0, xplmFont_Basic);
        sprintf(buf, "Draw: %10.3f,%10.3f,%10.3f %6.1f\xC2\xB0 %s", a->drawn.drawinfo.x, a->drawn.drawinfo.y, a->drawn.drawinfo.z, a->drawn.drawinfo.heading, a->drawn.instances[0] ? "" : "*");
        XPLMDrawString(color, left + 5, top - 50, buf, 0, xplmFont_Basic);
        top-=60;
        a=a->next;
    }
    right=20+(int)width;	/* For next time */
}
#endif	/* DO_ACTIVE_LIST */


#ifdef DEBUG
static void mybad(const char *inMessage)
{
    assert(inMessage!=NULL);
}
#endif


static int failinit(char *outDescription)
{
    XPLMDebugString("SeaTraffic: ");
    XPLMDebugString(outDescription);
    XPLMDebugString("\n");
    return 0;
}


/**********************************************************************
 Plugin entry points
 **********************************************************************/

PLUGIN_API int XPluginStart(char *outName, char *outSignature, char *outDescription)
{
    XPLMCreateFlightLoop_t flight_loop_params = { sizeof(XPLMCreateFlightLoop_t), xplm_FlightLoop_Phase_BeforeFlightModel, flightloop, NULL };
    size_t len;

    sprintf(outName, "SeaTraffic v%.2f", VERSION);
    strcpy(outSignature, "Marginal.SeaTraffic");
    strcpy(outDescription, "Shows animated marine traffic");

#ifdef DEBUG
    XPLMSetErrorCallback(mybad);
#endif

    /* Get path for my resources in posix format */
    XPLMEnableFeature("XPLM_USE_NATIVE_PATHS", 1);	/* X-Plane 10+ */
    XPLMGetPluginInfo(XPLMGetMyID(), NULL, mypath, NULL, NULL);
    posixify(mypath);
    /* Plugin lives in <my folder>/<platform>/ */
    if (!parentdir(mypath) || !parentdir(mypath))
    {
        strcpy(outDescription, "Can't find my plugin");
        return failinit(outDescription);
    }

    XPLMGetSystemPath(syspath);
    posixify(syspath);
    len = strlen(syspath);
    relpath = strncmp(mypath, syspath, len) ? mypath : mypath+len;	/* resource path, relative to X-Plane system folder */

    if (!readroutes(mypath, outDescription)) { return failinit(outDescription); }	/* read routes.txt */

    ref_view_x   =XPLMFindDataRef("sim/graphics/view/view_x");
    ref_view_y   =XPLMFindDataRef("sim/graphics/view/view_y");
    ref_view_z   =XPLMFindDataRef("sim/graphics/view/view_z");
    ref_view_h   =XPLMFindDataRef("sim/graphics/view/view_heading");
    ref_plane_lat=XPLMFindDataRef("sim/flightmodel/position/latitude");
    ref_plane_lon=XPLMFindDataRef("sim/flightmodel/position/longitude");
    ref_monotonic=XPLMFindDataRef("sim/time/total_running_time_sec");
    if (!(ref_view_x && ref_view_y && ref_view_z && ref_view_h && ref_plane_lat && ref_plane_lon && ref_monotonic))
    {
        strcpy(outDescription, "Can't access X-Plane datarefs!");
        return failinit(outDescription);
    }

    srand(time(NULL));	/* Seed rng */

#ifdef DO_ACTIVE_LIST
    windowId = XPLMCreateWindow(10, 750, 310, 650, 1, drawdebug, NULL, NULL, NULL);	/* size overridden later */
# if IBM
    QueryPerformanceFrequency((LARGE_INTEGER *) &ticks_per_sec);
# endif
#endif

#ifdef DO_LOCAL_MAP
    if (XPLMMapExists(XPLM_MAP_USER_INTERFACE)) { mapcreated(XPLM_MAP_USER_INTERFACE, NULL); }
    XPLMRegisterMapCreationHook(mapcreated, NULL);
#endif

    createmenu();
    flight_loop = XPLMCreateFlightLoop(&flight_loop_params);

    return 1;
}

PLUGIN_API void XPluginStop(void)
{
    XPLMDestroyFlightLoop(flight_loop);
    live_enable(0);
    net_cancel();		/* Waits for any download to stop */
    XPLMDestroyMenu(menu);
    while (active_n) { retire(0); }
#ifdef DO_LOCAL_MAP
    if (map_layer) { XPLMDestroyMapLayer(map_layer); }
#endif
#ifdef DO_ACTIVE_LIST
    if (windowId) { XPLMDestroyWindow(windowId); }
#endif
}

PLUGIN_API int XPluginEnable(void)
{
    XPLMScheduleFlightLoop(flight_loop, -1, 1);
    return 1;
}

PLUGIN_API void XPluginDisable(void)
{
    active_route_t *a;

    XPLMScheduleFlightLoop(flight_loop, 0, 1);
    live_hide();
    for (a=active_routes; a; a=a->next) { ship_hide(&a->drawn); }	/* They'll be shown again if we're re-enabled */
}

PLUGIN_API void XPluginReceiveMessage(XPLMPluginID inFrom, int inMessage, void *inParam)
{
    if (inFrom == XPLM_PLUGIN_XPLANE && inMessage == XPLM_MSG_SCENERY_LOADED)
        readrenopt();		/* change to rendering options causes SCENERY_LOADED */
}
