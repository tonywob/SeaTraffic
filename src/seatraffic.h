/*
 * SeaTraffic
 *
 * (c) Jonathan Harris 2012
 * (c) Tony Wroblewski 2026
 *
 * Modified 22 December 2026 by Tony Wroblewski: updated for X-Plane 12, live ships.
 *
 */

#ifdef _MSC_VER
#  define _USE_MATH_DEFINES
#  define _CRT_SECURE_NO_DEPRECATE
#  define inline __forceinline
#else
#  include <sys/time.h>
#endif

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <sys/types.h>

/* Uses instancing and map layers, so requires X-Plane 11.50 or later */
#define XPLM200
#define XPLM210
#define XPLM300
#define XPLM301
#define XPLM303
#include "XPLMDataAccess.h"
#include "XPLMDisplay.h"
#include "XPLMGraphics.h"
#include "XPLMInstance.h"
#include "XPLMMap.h"
#include "XPLMMenus.h"
#include "XPLMPlugin.h"
#include "XPLMProcessing.h"
#include "XPLMScenery.h"
#include "XPLMUtilities.h"

#if IBM
#  include <windows.h>	/* must precede gl.h */
#endif
#if APL
#  define GL_SILENCE_DEPRECATION	/* OpenGL is still how plugins draw in X-Plane's map */
#  include <OpenGL/gl.h>
#else
#  include <GL/gl.h>
#endif

#if IBM
#  undef PATH_MAX
#  define PATH_MAX 1024		/* MAX_PATH isn't enough since the SDK needs 512, and paths are UTF-8 */
#endif

/* Version of assert that suppresses "variable ... set but not used" if the variable only exists for the purpose of the asserted expression */
#ifdef	NDEBUG
#  undef assert
#  define assert(expr)	((void)(expr))
#endif

/* constants */
#define DRAW_DISTANCE 20000.f	/* can see things a long way on water [m] */
#define DRAW_WAKE     12000.f
#define RENDERING_SCALE 32	/* multiplied by number of objects setting to give maximum number of active routes */
#define ACTIVE_DEFAULT  (2*RENDERING_SCALE)	/* if we can't read the setting */
#define ACTIVE_MAX      (4*RENDERING_SCALE)	/* "mega tons" */
#define TILE_RANGE 1		/* How many tiles away from plane's tile to render boats */
#define OBJ_VARIANT_MAX 8	/* How many physical objects to use for each virtual object in X-Plane's library */
#define HDG_HOLD_TIME 10.0f	/* Only update headings and altitudes periodically [s] */
#define LINGER_TIME 300.0f	/* How long should ships hang around at the dock at the end of their route [s] */
#define SHIP_SPACING 8		/* Try to space ships out by this many times their semilen */
#define RADIUS 6378145.f	/* from sim/physics/earth_radius_m [m] */
#define MAP_ICON_SIZE 7.f	/* Size of ships in map (semilen) [UI units] */
#define MAP_LABEL_SCALE 100.f	/* Only label ships in map when zoomed in to this scale [m / UI unit] */
#define WAKE_MINSPEED 5		/* Only draw wakes for ships going this fast [m/s] */
#define WAKE_MED 20		/* Draw medium wake for ships this large (semilen) [m] */
#define WAKE_BIG 40		/* Draw large  wake for ships this large (semilen) [m] */
#define WAKE_HUGE 150		/* Draw huge   wake for ships this large (semilen) [m] */
#define AIS_LEN_MAX 460		/* Longest ship in the world, more or less [m] */
#define AIS_SPEED_MAX 40.f	/* Anything faster is an error [m/s] */
#define AIS_CREDIT_MAX 256
#define LIVE_URL "https://ais.openwaters.io/v1/vessels"	/* https://openwaters.io/api/ais/#get-v1-vessels */
#define LIVE_FILTER "&kind=vessel&max_age=24h&max_age_moving=15m"
#define STRINGIFY2(x) #x
#define STRINGIFY(x) STRINGIFY2(x)
#define LIVE_USERAGENT "SeaTraffic/" STRINGIFY(VERSION) " (https://github.com/tonywob/SeaTraffic)"	/* Must include a contact. https://openwaters.io/user-agent/ */
#define LIVE_RANGE 0.35		/* Ask for ships this far from the plane [degrees of latitude] */
#define LIVE_INTERVAL 60	/* How often to ask. Limit is 20 times a minute [s] */
#define LIVE_INTERVAL_MIN 15	/* Ditto, if we're moving quickly [s] */
#define LIVE_INTERVAL_MAX 600	/* Ditto, if it isn't working [s] */
#define LIVE_WAIT 30		/* How long to wait for our first answer before showing ferry routes [s] */
#define LIVE_STALE 600		/* Give up on live ships if we haven't heard anything for this long [s] */
#define LIVE_SHIPS_MIN 3	/* Show ferry routes instead if there are fewer live ships than this in view */
#define LIVE_SELECT_INTERVAL 5	/* How often to choose which ships to show [s] */
#define LIVE_MODEL_TOLERANCE 0.08f	/* Choose from models whose length is within this proportion of the best */
#define LIVE_CONTAINER_LEN 320	/* Assume that cargo ships at least this long are container ships [m] */
#define LIVE_MODEL_MISMATCH 0.7f	/* Consider other types of ship if there's no model within this proportion. 0.7=half or double the length */
#define LIVE_MINSPEED 0.4f	/* Ships that are slower than this aren't really moving [m/s] */
#define LIVE_MINSPEED_PARKED 1.5f	/* Ditto, if they say that they're moored [m/s] */
#define LIVE_WAKE_MINSPEED 3.f	/* Only draw wakes for ships going this fast [m/s] */
#define LIVE_PREDICT_MAX 900	/* Keep a ship moving for this long after its last report [s] */
#define LIVE_CORRECTION_TIME 30	/* How quickly to correct a ship's position after a new report [s] */
#define LIVE_CORRECTION_MAX 8	/* Limit on the above, so ships don't dash about [m/s] */
#define LIVE_TURN_TIME 5	/* Ditto its heading [s] */
#define LIVE_TURN_RATE 3	/* Limit on the above [degrees/s] */
#define LIVE_JUMP 1000		/* Don't bother correcting if it's out by this much, just move it [m] */
#define LIVE_JITTER 50		/* Ignore movement of moored ships of less than this [m] */
#define LIVE_JITTER_HEADING 5.f	/* Ditto changes in heading [degrees] */
#define LIVE_PROBE_MOVING 1	/* How often to check that ships are still in the water [s] */
#define LIVE_PROBE_PARKED 10	/* Ditto, for ships that aren't moving [s] */
#define LIVE_DRY_TIME 60	/* Try again after this long if ship isn't in the water [s] */
#define MODEL_PARTS_MAX 8	/* How many .objs can make up a ship */
#define LIBRARY_PREFIX "marginal/seatraffic/"	/* library names */
#define LIBRARY_TOKEN_MAX 8 	/* token size */

/* rendering options */
#define DO_LOCAL_MAP
#ifdef DEBUG
#  define DO_ACTIVE_LIST
#endif

/* types */

/* Kinds of ships we recognise */
typedef enum	/* use -fshort-enums with gcc */
{
    leisure, tourist, cruise, ped_sml, ped_med, veh_sml, veh_med, veh_big, cargo, tanker, sail, work,
    ship_kind_count
} ship_kind_t;

/* Description of a kind of ship */
typedef struct
{
    unsigned int speed;				/* [m/s] */
    float semilen;				/* [m] */
    char token[LIBRARY_TOKEN_MAX];		/* token in routes.txt */
} ship_t;

struct ship_model_t;

/* A physical .obj */
typedef struct
{
    struct ship_model_t *model;			/* The model that this is part of */
    char *path;
    XPLMObjectRef ref;				/* NULL until async load completes, or if load failed */
    int is_sails;				/* Only shown when moving */
} ship_part_t;

/* A model of a ship, made up of one or more .objs drawn at the same location */
typedef struct ship_model_t
{
    const char *name;				/* For sorting */
    float len;					/* Overall length [m] */
    float bow;					/* How far the bow is in front of the .objs' origin [m] */
    int requested;				/* Have we started loading it? Not done until a ship needs it */
    int pending;				/* Number of parts still to be loaded */
    int part_n;
    ship_part_t parts[MODEL_PARTS_MAX];
} ship_model_t;

/* Models of a kind of ship */
typedef struct
{
    int obj_n;					/* Number of models */
    ship_model_t **objs;			/* Individually allocated since async loading holds pointers to them */
} ship_models_t;

/* Geolocation, used for route paths */
typedef struct
{
    float lat, lon;	/* we don't need double precision so save some memory */
} loc_t;

/* Current location */
typedef struct
{
    double lat, lon;	/* we do want double precision to prevent jerkiness */
} dloc_t;

/* A ship and its wake in X-Plane's world */
typedef struct
{
    ship_model_t *model;
    XPLMInstanceRef instances[MODEL_PARTS_MAX];	/* NULL if not currently shown */
    XPLMInstanceRef wake;			/* Ditto its wake */
    XPLMDrawInfo_t drawinfo;			/* Location of the ship's bow */
} drawn_ship_t;

/* X-Plane 1x1degree tile number */
typedef struct
{
    int south, west;
} tile_t;

/* What a ship says about itself over the Automatic Identification System */
typedef struct
{
    unsigned int mmsi;		/* Unique identity */
    int type;			/* https://www.navcen.uscg.gov/ais-class-a-static-voyage-message-5 , or 0 if unknown */
    int status;			/* Navigational status, or -1 if unknown */
    dloc_t loc;			/* Location of its antenna */
    float speed;		/* [m/s] */
    float course, heading;	/* Direction it's moving, and pointing [degrees], or -1 if unknown */
    float len;			/* [m], or 0 if unknown */
    float fore, starboard;	/* Location of ship's centre relative to its antenna [m] */
    double seen;		/* When it was there [s since 1970] */
    char name[32];
} ais_t;

/* A live ship */
typedef struct
{
    ais_t ais;			/* Its last report */
    double reported;		/* When it made the report, by our clock [s] */
    double dry_until;		/* Not in the water, so don't show it until then [s] */
    int active;			/* Are we showing it? Following only apply if so */
    drawn_ship_t drawn;		/* The ship in X-Plane's world */
    XPLMProbeRef ref_probe;	/* Terrain probe */
    double next_probe;		/* When to next check where the water is [s] */
    double altmsl;		/* Altitude [m] */
    dloc_t loc;			/* Current location of its centre */
    float heading;		/* Current heading [degrees] */
    double north, east;		/* Difference between current location and where it should be [m] */
    int afloat, stuck;		/* Has been in the water, and has just left it */
} live_ship_t;

typedef enum
{
    live_off, live_waiting, live_ok, live_none, live_failed
} live_state_t;

/* A web page */
typedef struct
{
    int status;			/* HTTP status, or 0 if we couldn't connect */
    char *text;
    size_t len;
    double date;		/* Server's idea of the time [s since 1970], or 0 */
    int retry_after;		/* How long the server has asked us to wait [s], or 0 */
    char error[256];
} response_t;

/* A route from routes.txt */
typedef struct
{
    loc_t *path;
#if defined(DO_LOCAL_MAP) || defined(DO_ACTIVE_LIST)
    char *name;
#endif
    ship_kind_t ship_kind;
    unsigned short pathlen;
} route_t;

/* List of routes */
typedef struct route_list_t
{
    struct route_list_t *next;
    route_t *route;
} route_list_t;

/* An active route */
typedef struct active_route_t
{
    struct active_route_t *next;
    const ship_t *ship;		/* Ship description */
    route_t *route;		/* The route it's on */
    int direction;		/* Traversing path 1=forwards, -1=reverse */
    int last_node;		/* The last node visited on that route */
    int new_node;		/* Flag indicating that state needs updating after hitting a new node */
    float last_hdg;		/* The heading we set off from last_node */
    float last_time, next_time;	/* Time we left last_node, expected time to hit the next node */
    drawn_ship_t drawn;		/* The ship in X-Plane's world */
    dloc_t loc;			/* Ship's current location */
    double altmsl;		/* Altitude */
    XPLMProbeRef ref_probe;	/* Terrain probe */
} active_route_t;


/* globals */
extern const ship_t ships[ship_kind_count];


/* prototypes */
int readroutes(char *mypath, char *err);
route_list_t *getroutesbytile(int south, int west);

route_list_t *route_list_add(route_list_t **route_list, route_t *route);
route_list_t *route_list_get_byroute(route_list_t *route_list, route_t *route);
route_t *route_list_pop(route_list_t **route_list, int n);
int route_list_length(route_list_t *route_list);
void route_list_free(route_list_t **route_list);

active_route_t *active_route_add(active_route_t **active_routes);
active_route_t *active_route_get(active_route_t *active_routes, int n);
active_route_t *active_route_get_byroute(active_route_t *active_routes, route_t *route);
void active_route_pop(active_route_t **active_routes, int n);
int active_route_length(active_route_t *active_routes);
void active_route_sort(active_route_t **active_routes, int active_n);

int models_init(const char *syspath, const char *respath);
ship_models_t *models_for_tile(int south, int west);
int model_ready(ship_model_t *model);
void loadobject(const char *path, XPLMObjectRef *ref);

int ais_decode(const char *text, ais_t **ships, char *credit, size_t credit_size);
double getdecimal(const char **c);
double utctime(int year, int month, int day, int hour, int minute, int second);

int net_init(void);
int net_start(const char *url, const char *agent);
response_t *net_finish(void);
void net_abandon(void);
void net_cancel(void);

int live_enable(int enable);
live_state_t live_update(dloc_t plane, float view_x, float view_z, int active_max);
void live_hide(void);
const live_ship_t *live_ships(int *n);
int live_moving(const live_ship_t *ship);
void live_locate(const live_ship_t *ship, dloc_t *loc, float *heading);
const char *live_credit(void);
void live_status(char *buffer, size_t size);

void draw_init(const char *respath);
void ship_init(drawn_ship_t *drawn, ship_model_t *model);
void ship_draw(drawn_ship_t *drawn, float semilen, int moving, int haswake, float view_x, float view_z);
void ship_hide(drawn_ship_t *drawn);
