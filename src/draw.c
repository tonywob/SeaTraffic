/*
 * SeaTraffic
 *
 * (c) Tony Wroblewski 2026
 *
 * Drawing ships and their wakes in X-Plane's world.
 *
 */

#include "seatraffic.h"

/* Globals */
static XPLMObjectRef wake_huge_ref, wake_big_ref, wake_med_ref, wake_sml_ref;


static inline int inrange(float xdist, float zdist, float range)
{
    return (xdist*xdist + zdist*zdist <= range*range);
}


/* Show, move or hide something in X-Plane's world */
static void place(XPLMInstanceRef *instance, XPLMObjectRef object, int visible, const XPLMDrawInfo_t *drawinfo)
{
    static const char *datarefs[] = { NULL };	/* We don't animate anything, but have to pass valid pointers */
    static const float data[] = { 0 };

    if (!visible || !object)			/* object may not have loaded yet */
    {
        if (*instance) { XPLMDestroyInstance(*instance); }
        *instance = NULL;
    }
    else if (*instance || (*instance = XPLMCreateInstance(object, datarefs)))
    {
        XPLMInstanceSetPosition(*instance, drawinfo, data);
    }
}


static void loadwake(const char *respath, const char *name, XPLMObjectRef *ref)
{
    char buffer[PATH_MAX];
    snprintf(buffer, sizeof(buffer), "%s%s", respath, name);
    loadobject(buffer, ref);
}


void draw_init(const char *respath)
{
    loadwake(respath, "wake_huge.obj", &wake_huge_ref);
    loadwake(respath, "wake_big.obj", &wake_big_ref);
    loadwake(respath, "wake_med.obj", &wake_med_ref);
    loadwake(respath, "wake_sml.obj", &wake_sml_ref);
}


/* Prepare to draw a new ship */
void ship_init(drawn_ship_t *drawn, ship_model_t *model)
{
    memset(drawn, 0, sizeof(drawn_ship_t));
    drawn->model = model;
    drawn->drawinfo.structSize = sizeof(XPLMDrawInfo_t);
}


/* Show, move or hide a ship, and its wake if it has one. drawinfo is the location of its bow. */
void ship_draw(drawn_ship_t *drawn, float semilen, int moving, int haswake, float view_x, float view_z)
{
    float xdist = drawn->drawinfo.x - view_x, zdist = drawn->drawinfo.z - view_z;
    const ship_model_t *model = drawn->model;
    XPLMDrawInfo_t origin;
    float hdg;
    int i;

    if (!inrange(xdist, zdist, DRAW_DISTANCE) || !model_ready(drawn->model))
    {
        ship_hide(drawn);
        return;
    }

    origin = drawn->drawinfo;
    hdg = origin.heading * (float) (M_PI/180);
    origin.x -= sinf(hdg) * model->bow;
    origin.z += cosf(hdg) * model->bow;
    for (i=0; i<model->part_n; i++)
        place(&drawn->instances[i], model->parts[i].ref, moving || !model->parts[i].is_sails, &origin);

    place(&drawn->wake,
          semilen >= WAKE_HUGE ? wake_huge_ref : (semilen >= WAKE_BIG ? wake_big_ref : (semilen >= WAKE_MED ? wake_med_ref : wake_sml_ref)),
          haswake && inrange(xdist, zdist, DRAW_WAKE),
          &drawn->drawinfo);
}


/* Remove a ship and its wake from X-Plane's world */
void ship_hide(drawn_ship_t *drawn)
{
    int i;
    for (i=0; i<MODEL_PARTS_MAX; i++)
        place(&drawn->instances[i], NULL, 0, NULL);
    place(&drawn->wake, NULL, 0, NULL);
}
