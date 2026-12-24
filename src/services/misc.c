/* conf.ini options, switch files, and miscellaneous service helpers. */
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "log.h"
#include "objc.h"
#include "services.h"

/* ---- one log line per key ---------------------------- */

static char **seen;              /* "prefix\x1fkey", open addressing, NULL = free */
static uint32_t seen_mask, seen_used;

static uint32_t hash_key(const char *s)
{
	uint32_t h = 2166136261u;   /* FNV-1a */
	for (; *s; s++)
		h = (h ^ (uint8_t)*s) * 16777619u;
	return h;
}

/* 1 when the key was already seen; records it otherwise */
static int seen_before(const char *prefix, const char *key)
{
	char buf[256];
	snprintf(buf, sizeof(buf), "%s\x1f%s", prefix, key);
	if ((seen_used + 1) * 4 > (seen ? seen_mask + 1 : 0) * 3) {
		uint32_t old = seen ? seen_mask + 1 : 0, cap = old ? old * 2 : 64;
		char **t = calloc(cap, sizeof(*t));
		for (uint32_t i = 0; i < old; i++) {
			if (!seen[i])
				continue;
			uint32_t j = hash_key(seen[i]) & (cap - 1);
			while (t[j])
				j = (j + 1) & (cap - 1);
			t[j] = seen[i];
		}
		free(seen);
		seen = t;
		seen_mask = cap - 1;
	}
	uint32_t j = hash_key(buf) & seen_mask;
	while (seen[j]) {
		if (strcmp(seen[j], buf) == 0)
			return 1;
		j = (j + 1) & seen_mask;
	}
	seen[j] = strdup(buf);
	seen_used++;
	return 0;
}

void svc_note(const char *prefix, const char *key, const char *fmt, ...)
{
	if (seen_before(prefix, key))
		return;
	char msg[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	tlog("%s: %s", prefix, msg);
}

void svc_fail(const char *prefix, const char *name, int value)
{
	svc_note(prefix, name, "%s -> %d (stub)", name, value);
}

/* ---- the options: DATA_DIR/conf.ini, then a file of the option's name ---------
 *
 * conf.ini holds one "name=value" a line (value 1/0, on/off, yes/no or
 * true/false; ';' or '#' starts a comment; [sections] are ignored). An
 * option it names takes its value from there; one it does not name is on
 * when a file of its name exists in DATA_DIR, as before; and "60fps",
 * "fullspeed" and "widescreen" are on by default. When conf.ini is missing, a default one is
 * written. It is read once, at the first call (on the main thread, before
 * any other thread asks). */
#define CONF_PATH DATA_DIR "/conf.ini"
#define CONF_MAX 16384   /* the bytes of conf.ini that are read */

typedef struct {
	char name[32];
	int value;      /* the number, or 1/0 for on/off, yes/no, true/false */
	char text[64];  /* the value as written (custom_server: a host name and port) */
} conf_entry;

static conf_entry conf[256];
static int conf_n, conf_loaded;

static const char *const conf_defaults_on[] = { "60fps", "fullspeed", "widescreen", "skiplogo" };

static const char conf_default_text[] =
	"; Marvel vs. Capcom 2 for PS Vita: options (1 on, 0 off)\n"
	";\n"
	"; 60fps: the PS2 game draws a frame at every vertical blank (60 a second).\n"
	"; fullspeed: matches run at 60 PS2 frames a second, as on the PS2.\n"
	"; gamespeed: the match speed whatever GAME SPEED or the players choose:\n"
	";   ios (one logic step a frame: the iOS version's speed, every step shown),\n"
	";   normal (+17%), turbo1 (+25%), turbo2 (+50%), or free (the game's choice).\n"
	"; matchspeed: with 60fps, the game frames a second in matches, 30 to 60\n"
	";   (40 is the iOS version's arcade speed, 60 the arcade's; unset: fullspeed\n"
	";   decides). Below 60, matches show that many frames a second.\n"
	"; widescreen: the picture fills the whole screen (stretched from the iPhone's\n"
	";   3:2 to 16:9); 0 keeps its shape, with black bars at the sides.\n"
	"; controls: the control type, whatever BUTTON CONFIG says. classic: TYPE A,\n"
	";   as on the consoles (4 attacks, L assist 1, R assist 2, L+R the 3-character\n"
	";   hyper combo; with 1 level, the point character's). ios: TYPE B, the\n"
	";   iPhone's (punch, kick, L assist and R SP, with a direction their flicks,\n"
	";   L+R hyper).\n"
	"; setupmenu: 1 shows the setup menu at every start, 0 not (hold SELECT while\n"
	";   the game starts to see it again).\n"
	"; skiplogo: 1 leaves out the CAPCOM logo at the start, 0 shows it.\n"
	"; custom_server: another lobby server for the online versus, host name or\n"
	";   IP and :port (25668 when none); empty: the official server.\n"
	"; Any other switch of the README's table can be set here too (name=1).\n"
	"60fps=1\n"
	"fullspeed=1\n"
	"gamespeed=ios\n"
	"widescreen=1\n"
	"controls=classic\n"
	"setupmenu=1\n"
	"skiplogo=1\n"
	"custom_server=\n";

static char *conf_trim(char *a, char *b)
{
	while (a < b && (*a == ' ' || *a == '\t'))
		a++;
	while (b > a && (b[-1] == ' ' || b[-1] == '\t' || b[-1] == '\r'))
		b--;
	*b = 0;
	return a;
}

static int conf_value(const char *v)
{
	if (!strcasecmp(v, "on") || !strcasecmp(v, "yes") || !strcasecmp(v, "true"))
		return 1;
	if (!strcasecmp(v, "off") || !strcasecmp(v, "no") || !strcasecmp(v, "false"))
		return 0;
	return atoi(v);
}

static void conf_load(void)
{
	static char text[CONF_MAX];
	conf_loaded = 1;
	SceUID fd = sceIoOpen(CONF_PATH, SCE_O_RDONLY, 0);
	if (fd < 0) {
		fd = sceIoOpen(CONF_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
		if (fd >= 0) {
			sceIoWrite(fd, conf_default_text, sizeof(conf_default_text) - 1);
			sceIoClose(fd);
			tlog("conf: conf.ini missing, defaults written: 60fps=1, fullspeed=1, gamespeed=ios, widescreen=1, controls=classic, setupmenu=1, skiplogo=1, custom_server=");
		}
		snprintf(text, sizeof(text), "%s", conf_default_text);
	} else {
		int n = sceIoRead(fd, text, sizeof(text) - 1);
		sceIoClose(fd);
		text[n > 0 ? n : 0] = 0;
	}
	char *line = text;
	while (*line) {
		char *end = strchr(line, '\n');
		char *next = end ? end + 1 : line + strlen(line);
		if (!end)
			end = next;
		char *c = line;
		while (c < end && *c != ';' && *c != '#')
			c++;
		char *eq = memchr(line, '=', c - line);
		if (eq) {
			char *k = conf_trim(line, eq), *v = conf_trim(eq + 1, c);
			if (*k && *k != '[' && strlen(k) < sizeof(conf[0].name)) {
				int i = conf_n;
				if (conf_n == (int)(sizeof(conf) / sizeof(conf[0]))) {
					/* full: a name already read still takes its later value */
					for (i = conf_n - 1; i >= 0 && strcasecmp(conf[i].name, k); i--)
						;
					if (i < 0)
						tlog("conf: over %d options: %s ignored", conf_n, k);
				}
				if (i >= 0) {
					snprintf(conf[i].name, sizeof(conf[0].name), "%s", k);
					conf[i].value = conf_value(v);
					snprintf(conf[i].text, sizeof(conf[0].text), "%s", v);
					if (i == conf_n)
						conf_n++;
				}
			}
		}
		line = next;
	}
	char list[512];
	int k = 0;
	list[0] = 0;
	for (int i = 0; i < conf_n && k < (int)sizeof(list); i++)
		k += snprintf(list + k, sizeof(list) - k, "%s%s=%s", i ? ", " : "", conf[i].name, conf[i].text);
	tlog("conf: conf.ini: %s", conf_n ? list : "(no options)");
}

const char *svc_option_text(const char *name)
{
	if (!conf_loaded)
		conf_load();
	for (int i = conf_n - 1; i >= 0; i--)
		if (!strcasecmp(conf[i].name, name))
			return conf[i].text;
	return NULL;
}

int svc_option_int(const char *name, int def)
{
	if (!conf_loaded)
		conf_load();
	for (int i = conf_n - 1; i >= 0; i--)
		if (!strcasecmp(conf[i].name, name))
			return conf[i].value;
	return def;
}

int svc_switch_file(const char *name)
{
	if (!conf_loaded)
		conf_load();
	for (int i = conf_n - 1; i >= 0; i--)   /* the last line wins */
		if (!strcasecmp(conf[i].name, name))
			return conf[i].value != 0;
	char path[128];
	SceIoStat st;
	snprintf(path, sizeof(path), DATA_DIR "/%s", name);
	if (sceIoGetstat(path, &st) >= 0)
		return 1;
	for (unsigned i = 0; i < sizeof(conf_defaults_on) / sizeof(conf_defaults_on[0]); i++)
		if (!strcasecmp(conf_defaults_on[i], name))
			return 1;
	return 0;
}

void svc_conf_reload(void)
{
	conf_n = 0;
	conf_load();
}

/* the key keys[i] the line [line, end) gives a value to (as conf_load reads
 * it), or -1; *eq_at and *comment_at: where its '=' and its comment are */
static int conf_line_key(const char *line, const char *end, const char *const *keys, int n, const char **eq_at,
                         const char **comment_at)
{
	const char *c = line;
	while (c < end && *c != ';' && *c != '#')
		c++;
	const char *eq = memchr(line, '=', c - line);
	if (!eq)
		return -1;
	const char *k = line, *ke = eq;
	while (k < ke && (*k == ' ' || *k == '\t'))
		k++;
	while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t'))
		ke--;
	for (int i = 0; i < n; i++)
		if ((size_t)(ke - k) == strlen(keys[i]) && !strncasecmp(k, keys[i], ke - k)) {
			*eq_at = eq;
			*comment_at = c;
			return i;
		}
	return -1;
}

int svc_conf_set(const char *const *keys, const char *const *values, int n)
{
	static char in[CONF_MAX];
	int len;
	SceUID fd;
	SceIoStat st;
	if (n > 32)
		return -1;
	/* the whole file or nothing: a conf.ini longer than what is read, or one
	 * that cannot be read, is not rewritten (that would lose its rest) */
	if (sceIoGetstat(CONF_PATH, &st) < 0)
		len = snprintf(in, sizeof(in), "%s", conf_default_text);   /* no conf.ini yet */
	else {
		if (st.st_size >= (SceOff)sizeof(in)) {
			tlog("conf: conf.ini %u bytes > %u: not rewritten", (unsigned)st.st_size,
			     (unsigned)sizeof(in) - 1);
			return -1;
		}
		fd = sceIoOpen(CONF_PATH, SCE_O_RDONLY, 0);
		len = fd >= 0 ? sceIoRead(fd, in, (SceSize)st.st_size) : -1;
		if (fd >= 0)
			sceIoClose(fd);
		if (len != (int)st.st_size) {
			tlog("conf: conf.ini read failed (0x%08x): not rewritten", (unsigned)(fd < 0 ? fd : len));
			return -1;
		}
	}
	in[len] = 0;
	/* room for every line to get the longest value, and for every key added */
	size_t cap = (size_t)len + 64, vmax = 0, lines = 1;
	for (int i = 0; i < n; i++) {
		cap += strlen(keys[i]) + strlen(values[i]) + 8;
		if (strlen(values[i]) > vmax)
			vmax = strlen(values[i]);
	}
	for (const char *p = in; (p = strchr(p, '\n')); p++)
		lines++;
	cap += lines * (vmax + 2);
	char *out = malloc(cap);
	if (!out)
		return -1;
	size_t o = 0;
	uint32_t seen = 0;   /* keys that have a line */
	const char *nl = strstr(in, "\r\n") ? "\r\n" : "\n";
	for (const char *line = in; *line;) {
		const char *end = strchr(line, '\n');
		const char *next = end ? end + 1 : line + strlen(line);
		if (!end)
			end = next;
		const char *body_end = end > line && end[-1] == '\r' ? end - 1 : end;
		const char *eq, *c;
		int i = conf_line_key(line, body_end, keys, n, &eq, &c);
		if (i >= 0) {
			/* every line that names the key gets the value (the last one wins),
			 * with its spelling, its comment and its line end kept */
			memcpy(out + o, line, eq + 1 - line);
			o += eq + 1 - line;
			o += sprintf(out + o, "%s%s", values[i], c < body_end ? " " : "");
			memcpy(out + o, c, next - c);
			o += next - c;
			seen |= 1u << i;
		} else {
			memcpy(out + o, line, next - line);
			o += next - line;
		}
		line = next;
	}
	for (int i = 0; i < n; i++)
		if (!(seen & (1u << i))) {
			if (o && out[o - 1] != '\n')
				o += sprintf(out + o, "%s", nl);
			o += sprintf(out + o, "%s=%s%s", keys[i], values[i], nl);
		}
	if (o >= sizeof(in)) {
		tlog("conf: new conf.ini %u bytes > %u: not written", (unsigned)o, (unsigned)sizeof(in) - 1);
		free(out);
		return -1;
	}
	/* a new file, then in place of the old one (sceIoRename does not replace
	 * an existing file); if the rename fails, the file is written directly */
	int r = -1;
	fd = sceIoOpen(CONF_PATH ".tmp", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	if (fd >= 0) {
		int w = sceIoWrite(fd, out, o);
		sceIoClose(fd);
		if (w == (int)o) {
			sceIoRemove(CONF_PATH);
			r = sceIoRename(CONF_PATH ".tmp", CONF_PATH) < 0 ? -1 : 0;
		}
		if (r < 0)
			sceIoRemove(CONF_PATH ".tmp");
	}
	if (r < 0) {
		fd = sceIoOpen(CONF_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
		if (fd >= 0) {
			r = sceIoWrite(fd, out, o) == (int)o ? 0 : -1;
			sceIoClose(fd);
		}
	}
	free(out);
	char list[256];
	int k = 0;
	list[0] = 0;
	for (int i = 0; i < n && k < (int)sizeof(list); i++)
		k += snprintf(list + k, sizeof(list) - k, "%s%s=%s", i ? ", " : "", keys[i], values[i]);
	tlog("conf: conf.ini %s: %s", r < 0 ? "write failed" : "written", list);
	return r;
}

/* ---- Foundation values ------------------------------------------------------- */

/* [cls sel] is answered (the class exists and is not an empty stub) */
static int has(Class cls, SEL sel) { return cls && objc_responds(cls, sel); }

id svc_number_int(int v)
{
	Class c = CLS("NSNumber");
	return has(c, S("numberWithInt:")) ? MSG(c, S("numberWithInt:"), (uint32_t)v) : 0;
}

id svc_number_ll(int64_t v)
{
	Class c = CLS("NSNumber");
	if (has(c, S("numberWithLongLong:")))
		return MSG(c, S("numberWithLongLong:"), (uint32_t)(uint64_t)v, (uint32_t)((uint64_t)v >> 32));
	return svc_number_int((int)v);
}

id svc_array(const id *objs, int n)
{
	Class c = CLS("NSArray");
	if (has(c, S("arrayWithObjects:count:")))
		return MSG(c, S("arrayWithObjects:count:"), (uint32_t)(uintptr_t)objs, (uint32_t)n);
	c = CLS("NSMutableArray");
	if (!has(c, S("array")))
		return 0;
	id a = MSG(c, S("array"));
	for (int i = 0; i < n; i++)
		MSG(a, S("addObject:"), objs[i]);
	return a;
}

id *svc_items(id coll, int *count)
{
	*count = 0;
	if (!coll)
		return NULL;
	id arr = coll;
	if (!objc_responds(arr, S("objectAtIndex:")) && objc_responds(arr, S("allObjects")))
		arr = MSG(arr, S("allObjects"));
	if (!objc_responds(arr, S("count")) || !objc_responds(arr, S("objectAtIndex:")))
		return NULL;
	int n = (int)MSG(arr, S("count"));
	id *out = malloc((n + 1) * sizeof(*out));
	for (int i = 0; i < n; i++)
		out[i] = MSG(arr, S("objectAtIndex:"), (uint32_t)i);
	*count = n;
	return out;
}

id svc_error(const char *domain, int code, const char *desc)
{
	id info = 0;
	if (desc) {
		id key = nsstr("NSLocalizedDescription"), value = nsstr(desc);
		Class d = CLS("NSDictionary"), md = CLS("NSMutableDictionary");
		if (has(d, S("dictionaryWithObject:forKey:"))) {
			info = MSG(d, S("dictionaryWithObject:forKey:"), value, key);
		} else if (has(md, S("dictionary"))) {
			info = MSG(md, S("dictionary"));
			MSG(info, S("setObject:forKey:"), value, key);
		}
	}
	Class e = CLS("NSError");
	if (!has(e, S("errorWithDomain:code:userInfo:")))
		return 0;
	return MSG(e, S("errorWithDomain:code:userInfo:"), nsstr(domain), (uint32_t)code, info);
}

/* ---- generic methods (also used by the other services .def files) ------------- */

id svc_m_nil(id self, SEL _cmd) { (void)self; (void)_cmd; return 0; }
signed char svc_m_no(id self, SEL _cmd) { (void)self; (void)_cmd; return 0; }
void svc_m_nop_obj(id self, SEL _cmd, id obj) { (void)self; (void)_cmd; (void)obj; }

/* ---- MessageUI: no mail account, no SMS ---------------------------------------- */

signed char misc_m_can_send_mail(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	svc_note("services", "mail", "MFMailComposeViewController canSendMail -> NO");
	return 0;
}

signed char misc_m_can_send_text(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	svc_note("services", "text", "MFMessageComposeViewController canSendText -> NO");
	return 0;
}

/* ---- MobileCoreServices: the UTI constants; no UTI database --------------------- */

uint32_t hle_kUTTypeImage, hle_kUTTypeMovie, hle_kUTTagClassFilenameExtension, hle_kUTTagClassMIMEType;

/* CFStringRef UTTypeCopyPreferredTagWithClass(CFStringRef uti, CFStringRef tagClass) */
id hle_UTTypeCopyPreferredTagWithClass(id uti, id tag_class)
{
	(void)uti;
	(void)tag_class;
	svc_fail("MobileCoreServices", "UTTypeCopyPreferredTagWithClass", 0);
	return 0;
}

/* CFStringRef UTTypeCreatePreferredIdentifierForTag(CFStringRef tagClass, CFStringRef tag, CFStringRef conformingTo) */
id hle_UTTypeCreatePreferredIdentifierForTag(id tag_class, id tag, id conforming)
{
	(void)tag_class;
	(void)tag;
	(void)conforming;
	svc_fail("MobileCoreServices", "UTTypeCreatePreferredIdentifierForTag", 0);
	return 0;
}

/* ---- setup ----------------------------------------------------------------------- */

/* The superclass of an HLE class that subclasses a UIKit class on iOS: the
 * first of names that exists. The I lines run after
 * every C line's class exists, so UIKit's classes are known here. */
static const char *super_of(const char *const *names, int n)
{
	for (int i = 0; i < n; i++)
		if (objc_class(names[i]))
			return names[i];
	return "NSObject";
}

void misc_init(void)
{
	static const char *const vc[] = { "UINavigationController", "UIViewController" };
	const char *sup = super_of(vc, 2);
	objc_define_class("MFMailComposeViewController", sup);
	objc_define_class("MFMessageComposeViewController", sup);
	if (strcmp(sup, vc[0]) != 0)
		tlog("services: MessageUI superclass %s (no UINavigationController)", sup);

	hle_kUTTypeImage = nsstr_const("public.image");
	hle_kUTTypeMovie = nsstr_const("public.movie");
	hle_kUTTagClassFilenameExtension = nsstr_const("public.filename-extension");
	hle_kUTTagClassMIMEType = nsstr_const("public.mime-type");
}
