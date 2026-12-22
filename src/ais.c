/*
 * SeaTraffic
 *
 * (c) Tony Wroblewski 2026
 *
 * Decoding of live ship positions, supplied as GeoJSON by https://ais.openwaters.io/v1/vessels
 *
 */

#include "seatraffic.h"

#define DEPTH_MAX 32			/* Limit on nesting of the JSON */

/* Position in the text. Text is NUL terminated so there's no need to check for running off the end. */
typedef struct
{
    const char *c;
    int bad;				/* Set on syntax error, after which nothing more is read */
} json_t;


static char peek(json_t *j)
{
    if (j->bad) { return 0; }
    while (*j->c==' ' || *j->c=='\t' || *j->c=='\r' || *j->c=='\n') { j->c++; }
    return *j->c;
}


/* Consume character if it's next */
static int got(json_t *j, char c)
{
    if (!c || peek(j) != c) { return 0; }
    j->c++;
    return -1;
}


static void expect(json_t *j, char c)
{
    if (!got(j, c)) { j->bad = -1; }
}


static int hexdigits(const char *c)
{
    int i, n=0;
    for (i=0; i<4; i++)
    {
        if (!isxdigit((unsigned char) c[i])) { return -1; }	/* Includes NUL */
        n = n*16 + (isdigit((unsigned char) c[i]) ? c[i]-'0' : (c[i]|32)-'a'+10);
    }
    return n;
}


/* Read a string into buffer, truncating it if necessary. Control characters are replaced with spaces. */
static void getstring(json_t *j, char *buffer, size_t size)
{
    size_t n=0;

    if (size) { *buffer = '\0'; }
    expect(j, '"');
    if (j->bad) { return; }
    while (*j->c != '"')
    {
        char utf8[4];
        int len=1, i;

        utf8[0] = *(j->c++);
        if (!utf8[0]) { j->c--; j->bad=-1; return; }
        if (utf8[0] == '\\')
        {
            if (!*j->c) { j->bad=-1; return; }
            utf8[0] = *(j->c++);
            switch (utf8[0])
            {
            case '"': case '\\': case '/':
                break;
            case 'b': case 'f': case 'n': case 'r': case 't':
                utf8[0] = ' ';
                break;
            case 'u':
                i = hexdigits(j->c);
                if (i < 0) { j->bad=-1; return; }
                j->c += 4;
                if (i < 0x80)
                {
                    utf8[0] = i;
                }
                else if (i < 0x800)
                {
                    utf8[0] = 0xc0 | (i>>6);
                    utf8[1] = 0x80 | (i & 0x3f);
                    len = 2;
                }
                else if (i >= 0xd800 && i < 0xe000)
                {
                    utf8[0] = '?';		/* Don't expect to see surrogates */
                }
                else
                {
                    utf8[0] = 0xe0 | (i>>12);
                    utf8[1] = 0x80 | ((i>>6) & 0x3f);
                    utf8[2] = 0x80 | (i & 0x3f);
                    len = 3;
                }
                break;
            default:
                j->bad=-1;
                return;
            }
        }
        if (len==1 && ((unsigned char) utf8[0] < ' ' || utf8[0] == 0x7f)) { utf8[0] = ' '; }
        if (size && n+len < size)
        {
            for (i=0; i<len; i++) { buffer[n++] = utf8[i]; }
        }
        else
        {
            size = 0;				/* Full */
        }
    }
    j->c++;

    /* Don't leave half a character at the end */
    if (buffer)
    {
        size_t start=n;
        while (start && (buffer[start-1] & 0xc0) == 0x80) { start--; }
        if (start && (buffer[start-1] & 0x80))
        {
            unsigned char lead = buffer[start-1];
            if (n-start+1 < (size_t) (lead >= 0xf0 ? 4 : (lead >= 0xe0 ? 3 : 2))) { n = start-1; }
        }
        buffer[n] = '\0';
    }
}


/* Skip over a value that we're not interested in */
static void skip(json_t *j, int depth)
{
    char c = peek(j);

    if (depth > DEPTH_MAX) { j->bad=-1; }
    if (j->bad) { return; }
    if (c == '"')
    {
        getstring(j, NULL, 0);
    }
    else if (c == '{' || c == '[')
    {
        char end = c=='{' ? '}' : ']';
        j->c++;
        if (got(j, end)) { return; }
        do
        {
            if (c == '{')
            {
                getstring(j, NULL, 0);
                expect(j, ':');
            }
            skip(j, depth+1);
        }
        while (got(j, ','));
        expect(j, end);
    }
    else
    {
        const char *start = j->c;
        while (isalnum((unsigned char) *j->c) || *j->c=='-' || *j->c=='+' || *j->c=='.') { j->c++; }
        if (j->c == start) { j->bad=-1; }
    }
}


/* Read a decimal number, and move past it. Not strtod or sscanf since they expect a decimal comma if another plugin has
 * set the locale. Doesn't handle exponents. */
double getdecimal(const char **c)
{
    double value=0, scale=1;
    int negative = (**c == '-');

    if (negative) { (*c)++; }
    for (; isdigit((unsigned char) **c); (*c)++)
        if (value < 1e10) { value = value*10 + (**c - '0'); }
    if (**c == '.')
        for ((*c)++; isdigit((unsigned char) **c); (*c)++)
            if (scale > 1e-12) { value += (**c - '0') * (scale /= 10); }
    return negative ? -value : value;
}


/* Read a number, or return missing if it's something else such as null */
static double getnumber(json_t *j, double missing)
{
    char c = peek(j);
    double value;

    if (c != '-' && !isdigit((unsigned char) c))
    {
        skip(j, 0);
        return missing;
    }

    if (c == '-' && !isdigit((unsigned char) j->c[1])) { j->bad=-1; return missing; }
    value = getdecimal(&j->c);
    if (*j->c=='e' || *j->c=='E')
    {
        /* Not used for any sensible value */
        skip(j, 0);
        return missing;
    }
    return fabs(value) < 2e9 ? value : missing;	/* Protect our callers from overflow */
}


/* Start reading an object's members. Returns non-zero if there's another member, and its name. */
static int nextmember(json_t *j, int *first, char *name, size_t size)
{
    if (*first)
    {
        *first = 0;
        expect(j, '{');
        if (got(j, '}')) { return 0; }
    }
    else if (!got(j, ','))
    {
        expect(j, '}');
        return 0;
    }
    getstring(j, name, size);
    expect(j, ':');
    return !j->bad;
}


/* Convert UTC date and time to seconds since 1970. Avoids gmtime & co, which vary between platforms. */
double utctime(int year, int month, int day, int hour, int minute, int second)
{
    /* http://howardhinnant.github.io/date_algorithms.html#days_from_civil */
    int era, yoe, doy, doe;
    year -= month <= 2;
    era = (year >= 0 ? year : year-399) / 400;
    yoe = year - era * 400;
    doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day-1;
    doe = yoe * 365 + yoe/4 - yoe/100 + doy;
    return (era * 146097.0 + doe - 719468) * 86400 + hour * 3600 + minute * 60 + second;
}


static void getproperties(json_t *j, ais_t *ship, int *isvessel)
{
    char name[16], value[32];
    int first=1, to_bow=-1, to_stern=-1, to_port=-1, to_starboard=-1;

    while (nextmember(j, &first, name, sizeof(name)))
    {
        if (!strcmp(name, "mmsi"))              { ship->mmsi = (unsigned int) fabs(getnumber(j, 0)); }
        else if (!strcmp(name, "type"))         { ship->type = (int) getnumber(j, 0); }
        else if (!strcmp(name, "nav_status"))   { ship->status = (int) getnumber(j, -1); }
        else if (!strcmp(name, "sog"))          { ship->speed = (float) (getnumber(j, 0) * (1852.0/3600)); }	/* knots -> m/s */
        else if (!strcmp(name, "cog"))          { ship->course = (float) getnumber(j, -1); }
        else if (!strcmp(name, "heading"))      { ship->heading = (float) getnumber(j, -1); }
        else if (!strcmp(name, "length"))       { ship->len = (float) getnumber(j, 0); }
        else if (!strcmp(name, "to_bow"))       { to_bow = (int) getnumber(j, -1); }
        else if (!strcmp(name, "to_stern"))     { to_stern = (int) getnumber(j, -1); }
        else if (!strcmp(name, "to_port"))      { to_port = (int) getnumber(j, -1); }
        else if (!strcmp(name, "to_starboard")) { to_starboard = (int) getnumber(j, -1); }
        else if (!strcmp(name, "name") && peek(j)=='"') { getstring(j, ship->name, sizeof(ship->name)); }
        else if (!strcmp(name, "kind") && peek(j)=='"')
        {
            getstring(j, value, sizeof(value));
            *isvessel = !strcmp(value, "vessel");
        }
        else if (!strcmp(name, "seen") && peek(j)=='"')
        {
            int year, month, day, hour, minute, second;
            getstring(j, value, sizeof(value));
            if (sscanf(value, "%4d-%2d-%2dT%2d:%2d:%2d", &year, &month, &day, &hour, &minute, &second) == 6)
                ship->seen = utctime(year, month, day, hour, minute, second);
        }
        else { skip(j, 0); }
    }

    /* Positions are of the ship's antenna, but we want its centre. */
    if (to_bow > 0 && to_stern >= 0 && to_bow <= AIS_LEN_MAX && to_stern <= AIS_LEN_MAX - to_bow) { ship->fore = (to_bow - to_stern) / 2.f; }
    if (to_port >= 0 && to_starboard > 0 && to_port <= AIS_LEN_MAX/4 && to_starboard <= AIS_LEN_MAX/4 - to_port) { ship->starboard = (to_starboard - to_port) / 2.f; }
}


static void getposition(json_t *j, ais_t *ship)
{
    char name[16];
    int first=1;

    while (nextmember(j, &first, name, sizeof(name)))
    {
        if (!strcmp(name, "coordinates") && got(j, '['))
        {
            ship->loc.lon = getnumber(j, 999);
            expect(j, ',');
            ship->loc.lat = getnumber(j, 999);
            while (got(j, ',')) { skip(j, 0); }	/* altitude? */
            expect(j, ']');
        }
        else { skip(j, 0); }
    }
}


/* Combine the credits for all of the sources, each of which can be a list of credits separated by ". " */
static void getcredits(json_t *j, char *credit, size_t size)
{
    char name[16], value[AIS_CREDIT_MAX];
    int first=1;

    while (nextmember(j, &first, name, sizeof(name)))
    {
        char *item, *next;

        if (peek(j) != '"')
        {
            skip(j, 0);
            continue;
        }
        getstring(j, value, sizeof(value));
        for (item = value; item; item = next)
        {
            if ((next = strstr(item, ". ")))
            {
                *next = '\0';
                next += 2;
            }
            if (*item && !strstr(credit, item) && strlen(credit) + strlen(item) + 3 <= size)
            {
                if (*credit) { strcat(credit, ", "); }
                strcat(credit, item);
            }
        }
    }
}


static int sortais(const void *a, const void *b)
{
    const ais_t *aa=a, *bb=b;
    if (aa->mmsi != bb->mmsi) { return aa->mmsi < bb->mmsi ? -1 : 1; }
    return aa->seen > bb->seen ? -1 : aa->seen < bb->seen;	/* newest first */
}


/* Decode GeoJSON to an array of ships, sorted by MMSI. Returns number of ships, or -1 if the text can't be decoded. */
int ais_decode(const char *text, ais_t **ships, char *credit, size_t credit_size)
{
    json_t json = { text, 0 }, *j = &json;
    char name[16];
    int first=1, found=0, n=0, size=0, i;

    *ships = NULL;
    *credit = '\0';

    while (nextmember(j, &first, name, sizeof(name)))
    {
        if (!strcmp(name, "attribution") && peek(j)=='{')
        {
            getcredits(j, credit, credit_size);
        }
        else if (!strcmp(name, "features") && got(j, '['))
        {
            found = 1;
            if (got(j, ']')) { continue; }
            do
            {
                ais_t ship = { 0 };
                int firstmember=1, isvessel=0;

                ship.status = -1;
                ship.course = ship.heading = -1;
                ship.loc.lat = ship.loc.lon = 999;
                while (nextmember(j, &firstmember, name, sizeof(name)))
                {
                    if (!strcmp(name, "geometry") && peek(j)=='{')
                        getposition(j, &ship);
                    else if (!strcmp(name, "properties") && peek(j)=='{')
                        getproperties(j, &ship, &isvessel);
                    else
                        skip(j, 0);
                }

                /* Discard anything implausible */
                if (j->bad || !isvessel || !ship.mmsi || !ship.seen ||
                    fabs(ship.loc.lat) > 89 || fabs(ship.loc.lon) > 180 ||
                    ship.speed < 0 || ship.speed > AIS_SPEED_MAX)
                    continue;
                if (!(ship.course >= 0 && ship.course < 360)) { ship.course = -1; }
                if (!(ship.heading >= 0 && ship.heading < 360)) { ship.heading = -1; }
                if (!(ship.len >= 3 && ship.len <= AIS_LEN_MAX)) { ship.len = 0; }

                if (n >= size)
                {
                    ais_t *bigger = realloc(*ships, (size = size ? size*2 : 256) * sizeof(ais_t));
                    if (!bigger) { j->bad = -1; break; }
                    *ships = bigger;
                }
                (*ships)[n++] = ship;
            }
            while (got(j, ','));
            expect(j, ']');
        }
        else { skip(j, 0); }
    }

    if (j->bad || !found)
    {
        free(*ships);
        *ships = NULL;
        return -1;
    }

    /* Sort, and remove duplicates */
    if (n)
    {
        int unique=1;
        qsort(*ships, n, sizeof(ais_t), sortais);
        for (i=1; i<n; i++)
            if ((*ships)[i].mmsi != (*ships)[unique-1].mmsi) { (*ships)[unique++] = (*ships)[i]; }
        n = unique;
    }
    return n;
}
