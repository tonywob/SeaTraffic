/*
 * SeaTraffic
 *
 * (c) Jonathan Harris 2015
 * (c) Tony Wroblewski 2026
 *
 * Modified 22 December 2026 by Tony Wroblewski: uses X-Plane's own ships, models made of several objects.
 *
 */

#include "seatraffic.h"

/* Globals */

static ship_models_t default_models[ship_kind_count] = { 0 };	/* The default set of models */
static ship_models_t *model_cache[180][360] = { 0 };		/* Per-tile sets of models */


typedef enum
{
    required,					/* Can't run without it */
    optional,					/* Use it if it exists */
    fallback					/* Only use it if we haven't already found something for this kind of ship */
} ship_library_need_t;

typedef struct
{
    ship_kind_t kind;
    char *name;
    ship_library_need_t need;
    float len, bow;				/* [m]. Measured from the .obj if not specified */
} ship_library_t;

static const char *systempath;			/* X-Plane system folder */

/* default objects */
static const ship_library_t default_library[] =
{
    /* X-Plane 12 has ships that can move, but has no ferries or cruise ships. All of the .objs exported under the same name
     * are parts of the same ship. Their dimensions are here because their .objs are large and so take a while to measure. */
    { leisure,	"lib/ships/Cruiser_621_001.obj", optional, 6, 3 },
    { leisure,	"lib/ships/Cruiser_621_002.obj", optional, 6, 3 },
    { leisure,	"lib/ships/Cruiser_621_003.obj", optional, 6, 3 },
    { leisure,	"lib/ships/Runabout_750_001.obj", optional, 8, 4 },
    { leisure,	"lib/ships/Runabout_750_002.obj", optional, 8, 4 },
    { leisure,	"lib/ships/Runabout_750_003.obj", optional, 8, 4 },
    { leisure,	"lib/ships/Cruiser_1200_001.obj", optional, 12, 6 },
    { leisure,	"lib/ships/Cruiser_1200_002.obj", optional, 12, 6 },
    { leisure,	"lib/ships/Speedboat_1300_001.obj", optional, 14, 7 },
    { leisure,	"lib/ships/Speedboat_1300_004.obj", optional, 14, 7 },
    { leisure,	"lib/ships/Cruiser_1900_001.obj", optional, 21, 10 },
    { leisure,	"lib/ships/Luxury_Yacht_6500_001.obj", optional, 65, 38 },
    { sail,	"lib/ships/Sail_1000_001.obj", optional, 10, 5 },
    { sail,	"lib/ships/Sail_1000_002.obj", optional, 10, 5 },
    { sail,	"lib/ships/Sail_1000_003.obj", optional, 10, 5 },
    { sail,	"lib/ships/Sail_1000_004.obj", optional, 10, 5 },
    { sail,	"lib/ships/Sail_1000_005.obj", optional, 10, 5 },
    { sail,	"lib/ships/Sail_1500_001.obj", optional, 15, 7.5 },
    { sail,	"lib/ships/Sail_1500_002.obj", optional, 15, 7.5 },
    { sail,	"lib/ships/Sail_1500_003.obj", optional, 15, 7.5 },
    { sail,	"lib/ships/Sail_1500_004.obj", optional, 15, 7.5 },
    { sail,	"lib/ships/Sail_1500_005.obj", optional, 15, 7.5 },
    { cargo,	"lib/ships/bulk_carriers/BulkCarrier_155A.obj", optional, 156, 79 },
    { cargo,	"lib/ships/bulk_carriers/BulkCarrier_155B.obj", optional, 156, 79 },
    { cargo,	"lib/ships/bulk_carriers/BulkCarrier_190A.obj", optional, 189, 94 },
    { cargo,	"lib/ships/bulk_carriers/BulkCarrier_190C.obj", optional, 189, 94 },
    { cargo,	"lib/ships/bulk_carriers/BulkCarrier_342B.obj", optional, 340, 170 },
    /* X-Plane also has 155C, 399C and 399F, but they aren't carrying any containers */
    { cargo,	"lib/ships/container_carriers/ContainerCarrier_155A.obj", optional, 156, 79 },
    { cargo,	"lib/ships/container_carriers/ContainerCarrier_155B.obj", optional, 156, 79 },
    { cargo,	"lib/ships/container_carriers/ContainerCarrier_399A.obj", optional, 402, 202 },
    { cargo,	"lib/ships/container_carriers/ContainerCarrier_399B.obj", optional, 402, 202 },
    { cargo,	"lib/ships/container_carriers/ContainerCarrier_399D.obj", optional, 402, 202 },
    { cargo,	"lib/ships/container_carriers/ContainerCarrier_399E.obj", optional, 402, 202 },
    { tanker,	"lib/ships/oil_tankers/OilTanker_183A.obj", optional, 183, 92 },
    { tanker,	"lib/ships/oil_tankers/OilTanker_183B.obj", optional, 183, 92 },
    { tanker,	"lib/ships/oil_tankers/OilTanker_190A.obj", optional, 194, 94 },
    { tanker,	"lib/ships/oil_tankers/OilTanker_250A.obj", optional, 249, 125 },
    { tanker,	"lib/ships/oil_tankers/OilTanker_250B.obj", optional, 249, 125 },
    { tanker,	"lib/ships/lng_carriers/LNGCarrier_190A.obj", optional, 189, 94 },
    { tanker,	"lib/ships/lng_carriers/LNGCarrier_190B.obj", optional, 194, 94 },
    { tanker,	"lib/ships/lng_carriers/LNGCarrier_190C.obj", optional, 189, 94 },
    { tanker,	"lib/ships/lng_carriers/LNGCarrier_190D.obj", optional, 194, 94 },

    /* OpenSceneryX */
    { leisure,	"opensceneryx/objects/vehicles/boats_ships/power.obj", fallback },
    { sail,	"opensceneryx/objects/vehicles/boats_ships/sail.obj", fallback },
    { tourist,	"opensceneryx/objects/vehicles/boats_ships/tour.obj" },
    { cruise,	"opensceneryx/objects/vehicles/boats_ships/cruise.obj" },
    { veh_big,	"opensceneryx/objects/vehicles/boats_ships/ferries.obj" },
    { cargo,	"opensceneryx/objects/vehicles/boats_ships/vehicle_carriers.obj", optional },
    { cargo,	"opensceneryx/objects/vehicles/boats_ships/container.obj", fallback },
    { work,	"opensceneryx/objects/vehicles/boats_ships/fishing.obj" },

    /* Ours */
    { ped_sml,	"Damen_2006_Green.obj" },
    { ped_sml,	"Damen_2006_Red.obj" },
    { ped_sml,	"Damen_2006_Sky.obj" },
    { ped_sml,	"Damen_2006_White.obj" },
    { ped_med,	"Damen_4212_Blue.obj" },
    { ped_med,	"Damen_4212_Green.obj" },
    { ped_med,	"Damen_4212_Orange.obj" },
    { ped_med,	"Damen_4212_Sky.obj" },
    { veh_sml,	"Damen_2010.obj" },
    { veh_med,	"River_crossing.obj" },
    { tanker,	"Aframax_tanker_Black.obj", fallback },
    { tanker,	"Aframax_tanker_Blue.obj", fallback },
    { tanker,	"Aframax_tanker_Grey.obj", fallback },
    { tanker,	"Aframax_tanker_Sky.obj", fallback },
};


static void objectloaded(XPLMObjectRef inObject, void *inRefcon)
{
    /* If it can't be loaded then inObject==NULL and X-Plane will have put its own message in Log.txt */
    XPLMObjectRef *ref = inRefcon;
    *ref = inObject;
}


/* Load object in the background. *ref must stay valid, and is NULL until the load completes. */
void loadobject(const char *path, XPLMObjectRef *ref)
{
    *ref = NULL;
    XPLMLoadObjectAsync(path, objectloaded, ref);
}


static void partloaded(XPLMObjectRef inObject, void *inRefcon)
{
    ship_part_t *part = inRefcon;
    part->ref = inObject;
    part->model->pending--;
}


/* Is this model ready to be drawn? Starts loading it in the background if not. */
int model_ready(ship_model_t *model)
{
    if (!model->requested)
    {
        int i;
        model->requested = -1;
        model->pending = model->part_n;
        for (i=0; i<model->part_n; i++)
        {
            model->parts[i].is_sails = (strstr(model->parts[i].path, "_Sails") != NULL);
            XPLMLoadObjectAsync(model->parts[i].path, partloaded, model->parts + i);
        }
    }
    return !model->pending && model->parts[0].ref;	/* First part is the hull. Can make do without the others. */
}


/* Work out the size of a ship from its .obj. Path is relative to X-Plane system folder. */
static void measure(ship_model_t *model)
{
    char buffer[PATH_MAX];
    float fore = 0, aft = 0;
    int found = 0;
    FILE *h;

    snprintf(buffer, sizeof(buffer), "%s%s", model->name[0]=='/' || strchr(model->name, ':') ? "" : systempath, model->name);
    if ((h = fopen(buffer, "r")))
    {
        while (fgets(buffer, sizeof(buffer), h))
        {
            const char *c = buffer;
            while (isspace((unsigned char) *c)) { c++; }
            if (c[0]=='V' && c[1]=='T' && isspace((unsigned char) c[2]))
            {
                /* We only want the third number */
                float z;
                int i;
                for (i=0, c+=2; i<2; i++)
                {
                    while (isspace((unsigned char) *c)) { c++; }
                    while (*c && !isspace((unsigned char) *c)) { c++; }
                }
                while (isspace((unsigned char) *c)) { c++; }
                if (*c!='-' && !isdigit((unsigned char) *c)) { continue; }
                z = (float) getdecimal(&c);
                if (!found || z<fore) { fore = z; }	/* Ships point along the -ve z axis */
                if (!found || z>aft)  { aft = z; }
                found = -1;
            }
        }
        fclose(h);
    }
    model->len = aft - fore;	/* 0 if we couldn't read it */
    model->bow = -fore;
}


/* Add a model to a kind of ship */
static ship_model_t *addmodel(ship_models_t *models)
{
    ship_model_t *model, **objs;

    if (!(objs = realloc(models->objs, (models->obj_n + 1) * sizeof(ship_model_t*))) ||
        !(models->objs = objs) ||
        !(model = calloc(1, sizeof(ship_model_t))))
    {
        XPLMDebugString("SeaTraffic: Out of memory!\n");
        return NULL;
    }
    models->objs[models->obj_n++] = model;
    return model;
}


/* Add an object to a model */
static int addpart(ship_model_t *model, const char *path)
{
    ship_part_t *part = model->parts + model->part_n;

    if (model->part_n >= MODEL_PARTS_MAX || !(part->path = strdup(path))) { return 0; }
    part->model = model;
    if (!model->part_n++) { model->name = part->path; }
    return -1;
}


/* Add a model that consists of a single object */
static void addsimplemodel(ship_models_t *models, const char *path)
{
    ship_model_t *model = addmodel(models);
    if (model)
    {
        if (addpart(model, path))
            measure(model);
        else
            free(models->objs[--models->obj_n]);
    }
}


/* Callback from XPLMLookupObjects used to count objects */
static void libraryloaddummy(const char *inFilePath, void *inRef)
{}


/* Callback from XPLMLookupObjects to add ship models */
static void libraryload(const char *inFilePath, void *inRef)
{
    const char *leaf = strrchr(inFilePath, '/');
    if (!leaf || strcmp(leaf, "/placeholder.obj"))	/* Skip OpenSceneryX placeholder */
        addsimplemodel(inRef, inFilePath);
}


/* Callback from XPLMLookupObjects to collect the parts of a X-Plane ship */
static void libraryloadpart(const char *inFilePath, void *inRef)
{
    addpart(inRef, inFilePath);
}


/* Add a ship from X-Plane's own library. */
static void addxplanemodel(ship_models_t *models, const ship_library_t *item)
{
    ship_model_t *model = addmodel(models);
    if (model)
    {
        int i;

        model->len = item->len;
        model->bow = item->bow;
        XPLMLookupObjects(item->name, 0.0f, 0.0f, libraryloadpart, model);
        for (i=0; i<model->part_n; i++)
            if (strstr(model->parts[i].path, "_BaseModel"))
            {
                /* Hull goes first. It may not be since some cargo is in a different library. */
                char *path = model->parts[i].path;
                model->parts[i].path = model->parts[0].path;
                model->name = model->parts[0].path = path;
                return;
            }

        /* This version of X-Plane doesn't have this ship */
        for (i=0; i<model->part_n; i++) { free(model->parts[i].path); }
        free(models->objs[--models->obj_n]);
    }
}


/* Are there custom models for this tile in the library? */
static int hascustommodels(int south, int west, int errorme)
{
    int i, found = 0;
    char name[sizeof(LIBRARY_PREFIX) + LIBRARY_TOKEN_MAX + 4] = LIBRARY_PREFIX;

    for (i=0; i<ship_kind_count; i++)
    {
        strcpy(name + sizeof(LIBRARY_PREFIX) - 1, ships[i].token);
        strcat(name, ".obj");
        if (XPLMLookupObjects(name, south, west, libraryloaddummy, NULL))
        {
            if (errorme)
            {
                XPLMDebugString("SeaTraffic: Missing REGION statement for customization of ship \"");
                XPLMDebugString(name);
                XPLMDebugString("\"\n");
                found = -1;
            }
            else
            {
                return -1;
            }
        }
    }
    return found;
}


ship_models_t *models_for_tile(int south, int west)
{
    if (west >= 180) { west -= 360; }		/* Longitude can be exactly 180 */
    if (!model_cache[south+90][west+180])
    {
        model_cache[south+90][west+180] = default_models;
        if (hascustommodels(south, west, 0))
        {
            /* Initiate load of custom models for this tile */
            ship_models_t *models = calloc(ship_kind_count, sizeof(ship_models_t));
            if (models)
            {
                int i;
                char name[sizeof(LIBRARY_PREFIX) + LIBRARY_TOKEN_MAX + 4] = LIBRARY_PREFIX;

                model_cache[south+90][west+180] = models;
                for (i=0; i<ship_kind_count; i++)
                {
                    strcpy(name + sizeof(LIBRARY_PREFIX) - 1, ships[i].token);
                    strcat(name, ".obj");
                    XPLMLookupObjects(name, south, west, libraryload, models + i);
                    if (!models[i].obj_n)
                    {
                        /* This particular kind is not customized - copy from default */
                        memcpy(models + i, default_models + i, sizeof(ship_models_t));
                    }
                }
            }
        }
    }
    return model_cache[south+90][west+180];
}


/* Initialisation - find default models. Called after scenery library has been scanned. */
int models_init(const char *syspath, const char *respath)
{
    int i, found[ship_kind_count] = { 0 };

    systempath = syspath;

    /* First check attempt to replace models outwith a region by looking at the poles */
    if (hascustommodels(89, 179, -1) || hascustommodels(-90, -180, -1))
        return 0;

    for (i=0; i<sizeof(default_library)/sizeof(ship_library_t); i++)
    {
        const char *name = default_library[i].name;
        ship_models_t *models = &default_models[default_library[i].kind];

        if (default_library[i].need == fallback && found[default_library[i].kind]) { continue; }
        if (!strchr(name, '/'))
        {
            /* Local resource */
            char path[PATH_MAX];
            snprintf(path, sizeof(path), "%s%s", respath, name);
            addsimplemodel(models, path);
        }
        else if (!strncmp(name, "lib/", 4))
        {
            /* X-Plane resource */
            addxplanemodel(models, &default_library[i]);
        }
        else
        {
            /* Library resource */
            XPLMLookupObjects(name, 0.0f, 0.0f, libraryload, models);
        }
        if (default_library[i].need != fallback)
            found[default_library[i].kind] = models->obj_n;
        if (models->obj_n <= 0 && default_library[i].need != optional)
        {
            XPLMDebugString("SeaTraffic: Can't find object \"");
            XPLMDebugString(name);
            XPLMDebugString("\"\n");
            return 0;
        }
    }
    return -1;
}
