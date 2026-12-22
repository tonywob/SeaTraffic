/*
 * SeaTraffic
 *
 * (c) Tony Wroblewski 2026
 *
 * Live ships. Positions come from https://openwaters.io/ais/ , which collects them from volunteers' AIS receivers.
 *
 */

#include "seatraffic.h"

/* Most model kinds that a type of ship might use */
#define KINDS_MAX 8

/* Globals */
static live_ship_t *ships_live = NULL;		/* sorted by MMSI */
static int ships_n = 0;
static live_state_t state = live_off;
static int have_net = 0;
static double enabled, next_fetch, last_fetch, last_success;	/* our clock [s] */
static int failures;
static dloc_t fetch_loc;			/* Where we last asked about */
static double next_select, last_update;
static char credit[AIS_CREDIT_MAX];
static char last_error[256];


/* Real time that has passed. Live ships keep moving when the sim is paused so can't use sim time. */
static double seconds(void)
{
#if IBM
    LARGE_INTEGER t, freq;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    return (double) t.QuadPart / (double) freq.QuadPart;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double) t.tv_sec + (double) t.tv_nsec / 1e9;
#endif
}


static inline float wrap180(float angle)
{
    angle = fmodf(angle, 360);
    return angle > 180 ? angle-360 : (angle < -180 ? angle+360 : angle);
}


/* Shift a location by some distance [m] */
static void shift(dloc_t *loc, double north, double east)
{
    const double degrees = 180*M_1_PI / (double) RADIUS;
    loc->lon += east * degrees / cos(loc->lat * (M_PI/180));
    loc->lat += north * degrees;
    if (loc->lon >= 180) { loc->lon -= 360; }
    else if (loc->lon < -180) { loc->lon += 360; }
}


int live_moving(const live_ship_t *ship)
{
    const ais_t *ais = &ship->ais;
    int parked = (ais->status == 1 || ais->status == 5 || ais->status == 6);	/* anchored, moored, aground */
    return ais->course >= 0 && ais->speed >= (parked ? LIVE_MINSPEED_PARKED : LIVE_MINSPEED);
}


/* Work out where the centre of a ship should be now, and which way it's pointing, from its last report */
static void estimate(const live_ship_t *ship, double now, dloc_t *loc, float *heading)
{
    const ais_t *ais = &ship->ais;
    double s, c;

    *loc = ais->loc;
    if (live_moving(ship))
    {
        double t = now - ship->reported, h = (double) ais->course * (M_PI/180);
        double d = (double) ais->speed * (t < LIVE_PREDICT_MAX ? t : LIVE_PREDICT_MAX);
        shift(loc, d * cos(h), d * sin(h));
    }

    /* Many small boats don't report a heading */
    *heading = ais->heading >= 0 ? ais->heading : (ais->course >= 0 ? ais->course : ais->mmsi % 360);

    s = sin((double) *heading * (M_PI/180));
    c = cos((double) *heading * (M_PI/180));
    shift(loc, ais->fore * c - ais->starboard * s, ais->fore * s + ais->starboard * c);
}


/* Where to show a ship on the map */
void live_locate(const live_ship_t *ship, dloc_t *loc, float *heading)
{
    if (ship->active)
    {
        *loc = ship->loc;
        *heading = ship->heading;
    }
    else
    {
        estimate(ship, seconds(), loc, heading);
    }
}


/* Choose the most appropriate model for a ship, given its AIS type and length. See https://api.vtexplorer.com/docs/ref-aistypes.html */
static ship_model_t *choosemodel(const ais_t *ais)
{
    static const ship_kind_t
        passenger[] = { ped_sml, ped_med, tourist, veh_med, veh_big, cruise, ship_kind_count },
        fast[]      = { ped_sml, ped_med, ship_kind_count },
        freight[]   = { cargo, ship_kind_count },
        liquid[]    = { tanker, ship_kind_count },
        sailing[]   = { sail, ship_kind_count },
        pleasure[]  = { leisure, ship_kind_count },
        other[]     = { work, ped_sml, ped_med, veh_med, cargo, ship_kind_count };
    const ship_kind_t *kinds;
    const ship_models_t *models;
    unsigned int hash = (ais->mmsi * 2654435761u) >> 16;	/* MMSIs of many large ships end in 000 */
    float len = ais->len, best = 1e9f;
    int i, k, n = 0, pass;

    switch (ais->type / 10)
    {
    case 4:  kinds = fast;      if (!len) { len = 40; }  break;
    case 6:  kinds = passenger; if (!len) { len = 40; }  break;
    case 7:
        kinds = freight;
        if (!len) { len = 156; }
        /* AIS doesn't distinguish between types of cargo ship, but nearly all of the longest are container ships */
        if (len >= LIVE_CONTAINER_LEN) { len = 402; }
        break;
    case 8:  kinds = liquid;    if (!len) { len = 183; } break;
    default:
        kinds = ais->type == 36 ? sailing : (ais->type == 37 ? pleasure : other);
        if (!len) { len = 12; }
    }

    models = models_for_tile((int) floor(ais->loc.lat), (int) floor(ais->loc.lon));

    /* First pass finds the closest length, second counts those that are about as good, third picks one of them.
     * Use the ship's identity to choose so that it always looks the same. */
    for (pass=0; pass<3; pass++)
    {
        int pick = n ? (int) (hash % n) : 0;
        if (pass == 1 && best > LIVE_MODEL_MISMATCH && kinds != other)
        {
            /* The right size matters more than the right type. e.g. we don't have any small tankers. */
            kinds = other;
            best = 1e9f;
            pass = 0;
        }
        for (k=0; kinds[k] != ship_kind_count; k++)
            for (i=0; i<models[kinds[k]].obj_n; i++)
            {
                ship_model_t *model = models[kinds[k]].objs[i];
                float cost = fabsf(logf((model->len > 0 ? model->len : ships[kinds[k]].semilen*2) / len));
                if (!pass)
                {
                    if (cost < best) { best = cost; }
                }
                else if (cost <= best + LIVE_MODEL_TOLERANCE)
                {
                    if (pass == 1) { n++; }
                    else if (!pick--) { return model; }
                }
            }
    }
    return NULL;	/* Can't happen */
}


static void deactivate(live_ship_t *ship)
{
    if (ship->active)
    {
        ship_hide(&ship->drawn);
        XPLMDestroyProbe(ship->ref_probe);
        ship->ref_probe = NULL;
        ship->active = 0;
    }
}


/* Remove all ships */
static void clear(void)
{
    int i;
    for (i=0; i<ships_n; i++) { deactivate(ships_live + i); }
    free(ships_live);
    ships_live = NULL;
    ships_n = 0;
}


/* Update a ship that we already know about */
static void updatereport(live_ship_t *ship, const ais_t *ais, double reported, double now)
{
    dloc_t loc;
    double north, east;
    float heading;
    int wasmoving = live_moving(ship);
    ais_t old = ship->ais;

    if (ais->seen < old.seen ||
        (ais->seen == old.seen && ais->type == old.type && ais->len == old.len && ais->heading == old.heading &&
         ais->fore == old.fore && ais->starboard == old.starboard && !strcmp(ais->name, old.name)))
    {
        return;					/* Nothing new */
    }
    ship->ais = *ais;
    ship->reported = reported;

    /* Ships report their type and size separately from their position, so don't forget them */
    if (!ship->ais.type) { ship->ais.type = old.type; }
    if (ship->ais.len <= 0) { ship->ais.len = old.len; }
    if (!*ship->ais.name) { strcpy(ship->ais.name, old.name); }

    if (!ship->active) { return; }
    if (ship->ais.type != old.type || ship->ais.len != old.len)
    {
        ship_model_t *model = choosemodel(&ship->ais);
        if (model && model != ship->drawn.model)
        {
            ship_hide(&ship->drawn);
            ship_init(&ship->drawn, model);
        }
    }

    /* Remove the difference between where we've been showing it and where it really is gradually */
    estimate(ship, now, &loc, &heading);
    north = (ship->loc.lat - loc.lat) * (M_PI/180) * (double) RADIUS;
    east = (double) wrap180((float) (ship->loc.lon - loc.lon)) * cos(loc.lat * (M_PI/180)) * (M_PI/180) * (double) RADIUS;
    if (!wasmoving && !live_moving(ship) && fabs(north) < LIVE_JITTER && fabs(east) < LIVE_JITTER &&
        ship->ais.fore == old.fore && ship->ais.starboard == old.starboard &&
        (ais->heading < 0 || (old.heading >= 0 && fabsf(wrap180(ais->heading - old.heading)) < LIVE_JITTER_HEADING)))
    {
        /* It's just GPS noise */
        ship->ais.loc = old.loc;
        ship->ais.course = old.course;
        ship->ais.heading = old.heading;
    }
    else
    {
        /* If it's way out, or we can't get there without crossing land, then start again at the new location */
        if (ship->stuck || fabs(north) > LIVE_JUMP || fabs(east) > LIVE_JUMP) { deactivate(ship); }
        ship->north = north;
        ship->east = east;
    }
}


/* Combine new reports with what we already know. Both are sorted by MMSI. */
static int merge(const ais_t *reports, int n, double utcnow, double now)
{
    live_ship_t *merged = NULL;
    int i, j=0;

    if (n && !(merged = calloc(n, sizeof(live_ship_t)))) { return 0; }
    for (i=0; i<n; i++)
    {
        double age = utcnow - reports[i].seen;
        double reported = now - (age > 0 ? age : 0);

        while (j < ships_n && ships_live[j].ais.mmsi < reports[i].mmsi) { deactivate(ships_live + j++); }	/* Gone */
        if (j < ships_n && ships_live[j].ais.mmsi == reports[i].mmsi)
        {
            updatereport(ships_live + j, reports + i, reported, now);
            merged[i] = ships_live[j++];
        }
        else
        {
            merged[i].ais = reports[i];
            merged[i].reported = reported;
        }
    }
    while (j < ships_n) { deactivate(ships_live + j++); }
    free(ships_live);
    ships_live = merged;
    ships_n = n;
    next_select = now;
    return -1;
}


typedef struct
{
    float score;
    int i;
} score_t;

static int sortscore(const void *a, const void *b)
{
    float sa = ((const score_t *) a)->score, sb = ((const score_t *) b)->score;
    return sa > sb ? -1 : sa < sb;
}


/* Choose which ships to show, preferring those that look biggest and those that are moving */
static void selectships(double now, float view_x, float view_z, int active_max)
{
    score_t *scores;
    int i, n=0;

    if (!ships_n || !(scores = malloc(ships_n * sizeof(score_t)))) { return; }
    for (i=0; i<ships_n; i++)
    {
        live_ship_t *ship = ships_live + i;
        dloc_t loc;
        float heading, dist;
        double x, y, z;

        live_locate(ship, &loc, &heading);
        XPLMWorldToLocal(loc.lat, loc.lon, 0.0, &x, &y, &z);
        dist = hypotf((float) x - view_x, (float) z - view_z);
        if (dist > DRAW_DISTANCE * 1.05f || now < ship->dry_until)
        {
            deactivate(ship);
            continue;
        }
        scores[n].i = i;
        scores[n++].score = (ship->ais.len > 0 ? ship->ais.len : 12) / (dist > 200 ? dist : 200) *
            (live_moving(ship) ? 3 : 1) * (ship->active ? 1.25f : 1);	/* Stick with those that we're already showing */
    }
    qsort(scores, n, sizeof(score_t), sortscore);

    for (i=active_max; i<n; i++) { deactivate(ships_live + scores[i].i); }
    for (i=0; i<n && i<active_max; i++)
    {
        live_ship_t *ship = ships_live + scores[i].i;
        ship_model_t *model;
        if (!ship->active && (model = choosemodel(&ship->ais)))
        {
            ship_init(&ship->drawn, model);
            ship->ref_probe = XPLMCreateProbe(xplm_ProbeY);
            ship->active = -1;
            ship->afloat = ship->stuck = 0;
            ship->north = ship->east = 0;
            ship->next_probe = 0;
            estimate(ship, now, &ship->loc, &ship->heading);
        }
    }
    free(scores);
}


/* Work out where a ship is now, and show it if visible is set */
static void moveship(live_ship_t *ship, double now, double elapsed, float view_x, float view_z, int visible)
{
    const ship_model_t *model = ship->drawn.model;
    float semilen = (model->len > 0 ? model->len : ship->ais.len) / 2;
    XPLMDrawInfo_t *drawinfo = &ship->drawn.drawinfo;
    double x, y, z;
    int moving;

    if (!ship->stuck)
    {
        double error = hypot(ship->north, ship->east);
        double correction = error * (1 - exp(-elapsed / LIVE_CORRECTION_TIME));
        float target, turn, turnmax = (float) (LIVE_TURN_RATE * elapsed);

        if (correction > LIVE_CORRECTION_MAX * elapsed) { correction = LIVE_CORRECTION_MAX * elapsed; }
        if (error > 0)
        {
            ship->north *= 1 - correction / error;
            ship->east *= 1 - correction / error;
        }
        estimate(ship, now, &ship->loc, &target);
        shift(&ship->loc, ship->north, ship->east);

        turn = wrap180(target - ship->heading) * (float) (1 - exp(-elapsed / LIVE_TURN_TIME));
        ship->heading += turn > turnmax ? turnmax : (turn < -turnmax ? -turnmax : turn);
        ship->heading = fmodf(ship->heading + 360, 360);
    }

    if (now >= ship->next_probe)
    {
        /* Not everything is at sea level. And is it in the water? Positions, scenery and our guesses aren't that accurate. */
        XPLMProbeInfo_t probeinfo;
        XPLMProbeResult result;

        probeinfo.structSize = sizeof(XPLMProbeInfo_t);
        XPLMWorldToLocal(ship->loc.lat, ship->loc.lon, 0.0, &x, &y, &z);
        result = XPLMProbeTerrainXYZ(ship->ref_probe, (float) x, (float) y, (float) z, &probeinfo);
        if (result == xplm_ProbeHitTerrain && probeinfo.is_wet)
        {
            ship->altmsl = (double) probeinfo.locationY - y;
            ship->afloat = -1;
            ship->next_probe = now + (live_moving(ship) ? LIVE_PROBE_MOVING : LIVE_PROBE_PARKED);
        }
        else if (ship->afloat && live_moving(ship))
        {
            /* Our guess has taken it ashore. Wait there for its next report. */
            ship->stuck = -1;
            ship->next_probe = now + LIVE_PROBE_PARKED;
        }
        else
        {
            ship->dry_until = now + LIVE_DRY_TIME;
            deactivate(ship);
            return;
        }
    }

    if (!visible)
    {
        ship_hide(&ship->drawn);
        return;
    }

    /* We draw relative to the bow */
    XPLMWorldToLocal(ship->loc.lat, ship->loc.lon, ship->altmsl, &x, &y, &z);
    drawinfo->heading = ship->heading;
    drawinfo->x = (float) x + sinf(ship->heading * (float) (M_PI/180)) * semilen;
    drawinfo->y = (float) y;
    drawinfo->z = (float) z - cosf(ship->heading * (float) (M_PI/180)) * semilen;
    moving = !ship->stuck && live_moving(ship);
    ship_draw(&ship->drawn, semilen, moving, moving && ship->ais.speed >= LIVE_WAKE_MINSPEED, view_x, view_z);
}


/* Write a number of tenths. Not %f since that uses a decimal comma if another plugin has set the locale. */
static void tenths(char *buffer, size_t size, int value)
{
    snprintf(buffer, size, "%s%d.%d", value < 0 ? "-" : "", abs(value) / 10, abs(value) % 10);
}


/* Ask about ships around this location */
static void startfetch(dloc_t loc, double now)
{
    char url[512], s[16], n[16], w[16], e[16];
    double width;
    int south, north, west, east;

    /* No need to say exactly where we are, so round to tenths of a degree */
    width = LIVE_RANGE / cos(loc.lat * (M_PI/180));
    if (width > LIVE_RANGE*10) { width = LIVE_RANGE*10; }
    south = (int) floor((loc.lat - LIVE_RANGE) * 10);
    north = (int) ceil((loc.lat + LIVE_RANGE) * 10);
    west = (int) floor((loc.lon - width) * 10);
    east = (int) ceil((loc.lon + width) * 10);
    tenths(s, sizeof(s), south < -900 ? -900 : south);
    tenths(n, sizeof(n), north > 900 ? 900 : north);
    tenths(w, sizeof(w), west < -1800 ? west+3600 : west);
    tenths(e, sizeof(e), east > 1800 ? east-3600 : east);

    if (west < -1800 || east > 1800)	/* Spans the 180 degree meridian */
        snprintf(url, sizeof(url), LIVE_URL "?bbox=%s,%s,%s,180&bbox=%s,-180,%s,%s" LIVE_FILTER, s, w, n, s, n, e);
    else
        snprintf(url, sizeof(url), LIVE_URL "?bbox=%s,%s,%s,%s" LIVE_FILTER, s, w, n, e);

    if (net_start(url, LIVE_USERAGENT))
    {
        fetch_loc = loc;
        last_fetch = now;
        next_fetch = now + LIVE_INTERVAL;
    }
    else
    {
        next_fetch = now + 1;		/* Still waiting for one that we abandoned */
    }
}


static void failed(const response_t *response, double now)
{
    char error[256];

    if (response->status == 200)
        snprintf(error, sizeof(error), "Can't understand the reply");
    else if (response->status)
        snprintf(error, sizeof(error), "HTTP status %d", response->status);
    else
        snprintf(error, sizeof(error), "%s", response->error);
    if (strcmp(error, last_error))		/* Don't fill up the log */
    {
        strcpy(last_error, error);
        XPLMDebugString("SeaTraffic: Can't get live ships: ");
        XPLMDebugString(error);
        XPLMDebugString("\n");
    }

    /* Wait for longer each time */
    failures++;
    next_fetch = now + (failures < 5 ? LIVE_INTERVAL * failures : LIVE_INTERVAL_MAX);
    if (response->status == 401 || response->status == 403) { next_fetch = now + LIVE_INTERVAL_MAX; }
    if (response->retry_after > 0 && next_fetch < now + response->retry_after) { next_fetch = now + response->retry_after; }

    if (state == live_waiting) { state = live_failed; }
}


static void handleresponse(response_t *response, double now)
{
    ais_t *reports = NULL;
    int n = -1;

    if (response->status == 200 && response->text)
    {
        char newcredit[AIS_CREDIT_MAX];
        n = ais_decode(response->text, &reports, newcredit, sizeof(newcredit));
        if (n >= 0 && *newcredit) { strcpy(credit, newcredit); }
    }
    free(response->text);
    response->text = NULL;

    if (n < 0 || !merge(reports, n, response->date ? response->date : (double) time(NULL), now))
    {
        failed(response, now);
    }
    else
    {
        failures = 0;
        *last_error = '\0';
        last_success = now;
    }
    free(reports);
}


/* Update live ships and draw them. Called every frame. */
live_state_t live_update(dloc_t plane, float view_x, float view_z, int active_max)
{
    double now, elapsed;
    response_t *response;
    int i;

    if (state == live_off) { return state; }

    now = seconds();
    elapsed = now - last_update;
    last_update = now;

    if ((response = net_finish())) { handleresponse(response, now); }
    if (now >= next_fetch ||
        (!failures && now >= last_fetch + LIVE_INTERVAL_MIN &&
         (fabs(plane.lat - fetch_loc.lat) > LIVE_RANGE/2 ||
          fabs((double) wrap180((float) (plane.lon - fetch_loc.lon))) * cos(plane.lat * (M_PI/180)) > LIVE_RANGE/2)))
    {
        startfetch(plane, now);
    }

    /* Give up on what we know if it's too old, whatever the reason */
    if (now > last_success + (state == live_waiting ? LIVE_WAIT : LIVE_STALE))
    {
        clear();
        state = live_failed;
    }
    else if (last_success > enabled)
    {
        int afloat = 0, select = (now >= next_select);

        if (select)
        {
            next_select = now + LIVE_SELECT_INTERVAL;
            selectships(now, view_x, view_z, active_max);
        }

        /* Keep track of ships even if we're not showing them, so that we know when there's something worth showing */
        for (i=0; i<ships_n; i++)
            if (ships_live[i].active)
            {
                moveship(ships_live + i, now, elapsed, view_x, view_z, state == live_ok);
                if (ships_live[i].active) { afloat++; }
            }

        if (select)
        {
            if (afloat >= (state == live_ok ? LIVE_SHIPS_MIN/2 : LIVE_SHIPS_MIN))	/* Avoid flicking between them */
                state = live_ok;
            else
                state = failures ? live_failed : live_none;
        }
    }
    return state;
}


/* Turn live ships on or off. Returns whether they're on. */
int live_enable(int enable)
{
    if (enable && state == live_off)
    {
        if (!have_net && !(have_net = net_init()))
        {
            XPLMDebugString("SeaTraffic: Can't get live ships: libcurl isn't installed\n");
            return 0;
        }
        state = live_waiting;
        failures = 0;
        *last_error = '\0';
        next_fetch = next_select = 0;
        last_update = last_success = enabled = seconds();
    }
    else if (!enable && state != live_off)
    {
        net_abandon();
        clear();
        state = live_off;
    }
    return state != live_off;
}


/* Temporarily hide all ships, e.g. because plugin has been disabled */
void live_hide(void)
{
    int i;
    for (i=0; i<ships_n; i++) { deactivate(ships_live + i); }
}


const live_ship_t *live_ships(int *n)
{
    *n = state == live_ok ? ships_n : 0;
    return ships_live;
}


/* Who we have to thank */
const char *live_credit(void)
{
    return credit;
}


/* Describe what's going on */
void live_status(char *buffer, size_t size)
{
    switch (state)
    {
    case live_off:     snprintf(buffer, size, "Showing ferry routes"); break;
    case live_waiting: snprintf(buffer, size, "Looking for live ships..."); break;
    case live_ok:      snprintf(buffer, size, "%d live ships nearby", ships_n); break;
    case live_none:    snprintf(buffer, size, "No live ships here - showing ferry routes"); break;
    case live_failed:  snprintf(buffer, size, "Can't get live ships - showing ferry routes"); break;
    }
}
