/*
 * Draws made later, in a better order (part of eagl.c).
 *
 * The V3D draws a picture tile by tile into a small memory of its own. Each time CoreAnimation goes from one texture to
 * another, what has been drawn so far is stored, and loaded again when it comes back: a "pass". An ordinary picture of
 * the Home screen is 56 passes (every icon has a piece of what is behind it copied into a texture first, which is
 * then laid over the icon), and half of the GPU's time was loading and storing.
 *
 * So the draws are not given to Mesa as they come. Each is written down here with all it needs (the program and its
 * uniforms, the blending, its corners, which part of which texture it reads and which part of its own it writes), until
 * the picture is to be shown or somebody needs what is drawn. Then:
 *   - a draw whose pixels are all written over before anybody reads them is left out;
 *   - a texture used again and again for something small (the piece behind each icon) gets a place of its own
 *     for each use, side by side in one texture, so that one use needn't wait for the one before;
 *   - the draws are put in an order that gives few passes: of two draws that touch the same pixels (one of them
 *     writing) the order stays, all others may change places;
 *   - a pass that writes all of its tiles before it reads them does not load them;
 *   - an icon's corners are rounded by the picture's own fourth channel, not with a copy of what is behind (later_round());
 *   - a copy that is as good as what it was made from is not made, the original is read (later_fold());
 *   - pictures that are only blurred or shrunk are drawn at half or a quarter of their size (later_shrink());
 *   - for whoever reads the picture that is shown while it is being drawn, that part of it is drawn a second time in a place
 *     of its own (later_again()), so that the picture itself is drawn in one pass.
 * What comes out is the same but for a level or two of 255 (blurred backgrounds up to five while something moves, because of
 * the smaller ones). gllater=0 turns it off; gllater=check draws everything both ways and compares; eagl.c has the others.
 *
 * What is not followed here (a GL call that is not known, a program that is not CoreAnimation's plain kind, vertices
 * that are not in one array) first gets everything drawn that is waiting, and then goes its own way.
 */
#ifndef LATER_H
#define LATER_H

#define LATER_OPS       640
#define LATER_WORDS     ((LATER_OPS + 31) / 32)
#define LATER_VERTICES  (1u << 20)      /* bytes */
#define LATER_INDICES   32768
#define LATER_VALUES    98304           /* floats of uniforms */
#define LATER_TEXTURES  8192
#define LATER_PROGRAMS  160
#define LATER_UNIFORMS  16
#define LATER_FLOATS    28
#define LATER_RECTS     9
#define LATER_ATLAS     1024            /* the texture small uses are put side by side in, wide and high */
#define LATER_ATLASES   8
#define LATER_SLOT_W    512
#define LATER_SLOT_H    320
#define LATER_FLUSHES   10              /* CoreAnimation's flushes that may go by before what waits is drawn anyway */
#define LATER_TILE      64
#define LATER_TWINS     16
#define LATER_AGAIN     256
#define LATER_LOANS     12
#define LATER_PARTS     1024            /* rectangles that are read of the picture that is shown */
#define LATER_LARGE     900000          /* pixels: a texture that is worth a twin, or waiting for */

struct later_box { int x0, y0, x1, y1; };

enum { VALUE_NONE, VALUE_1F, VALUE_2F, VALUE_3F, VALUE_4F, VALUE_1I, VALUE_M4 };
static const uint8_t value_floats[] = { 0, 1, 2, 3, 4, 1, 16 };

struct later_value {
	uint8_t kind, count;            /* count: of vectors */
	float v[LATER_FLOATS];
};

/* How a program finds its place in the texture on a unit. */
enum { READS_NOT, READS_CORNER0, READS_CORNER1, READS_BEHIND, READS_BLUR, READS_ANYWHERE };

struct later_program {
	GLuint name;
	bool followed;                  /* the draws of it can wait */
	uint8_t reads[4];               /* by unit */
	bool movable[4];                /* ... and the place it reads can be moved by its uniforms alone */
	bool clamped[4];                /* ... that is held within coord_arg */
	int8_t texmat[2], texmat_behind, offset;        /* where those uniforms are (-1: it has none) */
	int8_t clamp;                   /* coord_arg, which holds a place in a texture within a box */
	bool copies;                    /* it gives the texture as it is */
	bool inside, outside;           /* it gives how much of a pixel is within a shape; the texture where it isn't (later_round()) */
	uint32_t shape;                 /* ... which shape: the text that computes it */
	bool edges;                     /* it draws the edges of a shape itself */
	bool places[2];                 /* it uses the first, the second place its corners have in textures */
	struct later_value given[LATER_UNIFORMS];       /* as CoreAnimation has them */
	struct later_value applied[LATER_UNIFORMS];     /* as Mesa has them */
};

struct later_texture {
	uint16_t width, height;         /* (0: not known) */
	bool plain;                     /* four bytes a pixel, not an IOSurface */
	bool image;                     /* an IOSurface, or the display's picture */
	uint8_t given, applied;         /* its filters and what is past its edges (texture_code()) */
	uint16_t waiting;               /* how many draws that wait name it */
	uint8_t held;                   /* what is in it is in this twin of it alone (0: not so) */
	uint8_t loan;                   /* what is in it is in another texture (0: not so), later.loans[loan - 1] */
	uint8_t lent;                   /* how many others have theirs in it */
	struct later_box part;          /* (for the check: all that is wanted of it, if only a part was used last) */
};

struct later_read {
	GLuint texture;
	uint8_t code;
	struct later_box box;           /* the pixels it reads at most */
	int slot;                       /* (-1: the texture itself) */
	uint8_t twin;                   /* its smaller twin (0: not), later.twins[twin - 1] */
};

struct later_op {
	bool clear, blend, solid_all, dead;
	bool itself;                    /* it reads the texture it draws into: what was there before the pass it is in */
	GLuint framebuffer, texture;
	int width, height;              /* of the texture it draws into */
	int view[4];
	struct later_box box;           /* the pixels it can write */
	struct later_box owed;          /* a clear that is moved: what it was to clear */
	struct later_box kills;         /* all of these it writes over, whatever was there (empty: none) */
	unsigned rects;
	struct later_box rect[LATER_RECTS];     /* ... by its corners, each rectangle */
	GLenum source, destination;
	float colour[4];                /* a clear's */
	struct later_program *program;
	GLenum mode;
	unsigned vertices, vertex_bytes;        /* where its corners are, in later.vertices */
	unsigned indices, count;
	unsigned layout;
	struct { uint8_t location, kind, count; uint32_t at; } values[LATER_UNIFORMS];
	unsigned value_count;
	struct later_read read[4];
	int slot;                       /* where it draws instead of its texture (-1: there) */
	uint8_t twin;                   /* ... or into this smaller twin of it (0: not) */
	bool copied;                    /* it copies a rectangle as it is, pixel for pixel: from this far away */
	bool folded;                    /* ... and somebody reads what it copied from instead */
	int copied_x, copied_y;
	bool rounds;                    /* the last of four that round corners (later_round()) */
	uint8_t round;                  /* ROUND_MASK, ROUND_FILL */
	bool again;                     /* a draw made once more somewhere else: its uniforms are the first one's */
	uint8_t part_count;             /* the rectangles of the texture on unit 0 it reads, six corners each (0: not looked at) */
	uint16_t part;                  /* ... in later.parts */
	unsigned flush;
};

enum { ROUND_NOT, ROUND_MASK, ROUND_FILL };

struct later_layout {
	unsigned stride;
	struct { bool on, normalized; uint8_t size; GLenum type; uint16_t offset; } a[8];
};

struct later_slot {
	int atlas, x, y;
	struct later_box box;           /* of the texture's own pixels, what it holds */
	int width, height;              /* that texture's */
	unsigned shift;                 /* drawn so much smaller */
	GLuint of;                      /* what is there is a second time what is in this texture (later_again()) */
};

/* A copy that has not been made: whoever reads the texture reads that one instead (later_fold()). */
struct later_loan {
	GLuint texture, from;           /* (0: none) */
	int x, y;                       /* where its first pixel is in the other */
	struct later_box box;           /* its pixels that were copied; the others are nothing at all */
	bool gone;                      /* CoreAnimation has deleted the other */
};

struct later_atlas {
	GLuint texture, framebuffer, of;
	int x, y, high;                 /* where the next one goes */
};

/* A smaller stand-in for a large texture (later_shrink()). */
struct later_twin {
	GLuint texture, framebuffer;
	int width, height;
	unsigned shift;
	bool used;                      /* in this picture */
	struct later_box drawn;         /* of the texture, how much is drawn into */
	GLuint of;                      /* the texture whose contents it holds after it (0: none) */
};

static struct {
	bool on, check, paused, still;  /* still: no use of a texture is moved (gllater_move=0) */
	bool same;                      /* the order is left as it is (gllater_same=1: does the check itself tell the truth?) */
	struct eagl *owner;             /* the first context that draws: the others are left as they are */
	struct later_op ops[LATER_OPS];
	unsigned count, flushes;
	uint8_t vertices[LATER_VERTICES];
	unsigned vertex_used;
	uint16_t indices[LATER_INDICES];
	unsigned index_used;
	float values[LATER_VALUES];
	unsigned value_used;
	struct later_texture textures[LATER_TEXTURES];
	struct later_program programs[LATER_PROGRAMS];
	unsigned program_count;
	struct later_layout layouts[8];
	unsigned layout_count;
	struct later_slot slots[LATER_OPS];
	unsigned slot_count;
	struct later_atlas atlases[LATER_ATLASES];
	struct later_twin twins[LATER_TWINS];
	struct later_loan loans[LATER_LOANS];
	GLuint over[2 * LATER_LOANS];   /* to be deleted when what waits is drawn */
	unsigned over_count;
	bool running;
	bool real;                      /* every copy is made (gllater_fold=0) */
	unsigned folded;
	bool full;                      /* no twins (gllater_twins=0) */
	bool split;                     /* the picture that is shown is read where it is (gllater_again=0) */
	bool square;                    /* corners are rounded as CoreAnimation does it (gllater_round=0) */
	struct later_box parts[LATER_PARTS];
	unsigned part_used;
	/* CoreAnimation's own state, that Mesa has too between runs */
	bool blend, scissor;
	bool separate;                  /* glBlendFuncSeparate() is in force */
	unsigned odd;                   /* capabilities that are on and are not followed here */
	GLenum source, destination;
	int view[4], box[4];
	struct { bool on, normalized; } arrays[8];
	bool state_known;
	/* what there was */
	unsigned runs, drawn, dead, passes, was_passes, unloaded, moved, shrunk, given_back, rounded_off, again, because[12];
	uint64_t pixels, loaded;
	uint64_t us;
	unsigned checked, wrong, rounded, off[8];
	int only;                       /* gllater_only=1: twins of what is smooth alone, 2: ... of masks alone, 3: ... of blurs alone */
	unsigned giving;
	int near;                       /* gllater=check: so far off a colour may be (gllater_near=2) */
	uint64_t rounded_pixels;
	unsigned lines;
	uint16_t refused[64], call[SLOTS]; /* draws not followed, by the line of this file; and calls that stopped the waiting */
} later;

enum { LATER_SHOWN, LATER_FINISH, LATER_CALL, LATER_TOUCHED, LATER_DELETED, LATER_FULL, LATER_FLUSHED, LATER_DRAW, LATER_FENCE, LATER_ATTACHED };
static const char *const later_why[] = { "shown", "finish", "another call", "a texture filled", "a texture deleted", "full", "a flush",
	"a draw not followed", "a fence", "attached" };

static void later_run(struct eagl *e, unsigned why);
static void later_give_back(struct eagl *e, GLuint name);
static void later_let_go(GLuint name);
static void later_real(struct eagl *e, GLuint name);
static const char *eagl_slot_name(unsigned offset);

static inline bool
later_for(struct eagl *e)
{
	if (later.on && later.owner == NULL) {
		later.owner = e;
	}
	return later.on && later.owner == e;
}

static inline bool
box_empty(struct later_box a)
{
	return a.x1 <= a.x0 || a.y1 <= a.y0;
}

static inline bool
box_meets(struct later_box a, struct later_box b)
{
	return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1 && !box_empty(a) && !box_empty(b);
}

static inline bool
box_holds(struct later_box a, struct later_box b)
{
	return box_empty(b) || (a.x0 <= b.x0 && a.y0 <= b.y0 && a.x1 >= b.x1 && a.y1 >= b.y1);
}

static inline struct later_box
box_both(struct later_box a, struct later_box b)
{
	if (box_empty(a)) {
		return b;
	}
	if (box_empty(b)) {
		return a;
	}
	return (struct later_box){ a.x0 < b.x0 ? a.x0 : b.x0, a.y0 < b.y0 ? a.y0 : b.y0, a.x1 > b.x1 ? a.x1 : b.x1, a.y1 > b.y1 ? a.y1 : b.y1 };
}

static inline struct later_box
box_common(struct later_box a, struct later_box b)
{
	return (struct later_box){ a.x0 > b.x0 ? a.x0 : b.x0, a.y0 > b.y0 ? a.y0 : b.y0, a.x1 < b.x1 ? a.x1 : b.x1, a.y1 < b.y1 ? a.y1 : b.y1 };
}

static inline long
box_area(struct later_box a)
{
	return box_empty(a) ? 0 : (long)(a.x1 - a.x0) * (long)(a.y1 - a.y0);
}

/* Do these rectangles together cover all of the box? */
static bool
boxes_cover(const struct later_box *r, unsigned count, struct later_box box)
{
	if (box_empty(box)) {
		return true;
	}
	/* the first that meets it is cut out, and what is left (four pieces at most) is asked of the others */
	for (unsigned i = 0; i < count; i++) {
		struct later_box c = r[i];

		if (!box_meets(c, box)) {
			continue;
		}
		return boxes_cover(r + i + 1, count - i - 1, (struct later_box){ box.x0, box.y0, box.x1, c.y0 < box.y1 ? c.y0 : box.y1 }) &&
		       boxes_cover(r + i + 1, count - i - 1, (struct later_box){ box.x0, c.y1 > box.y0 ? c.y1 : box.y0, box.x1, box.y1 }) &&
		       boxes_cover(r + i + 1, count - i - 1, (struct later_box){ box.x0, c.y0 > box.y0 ? c.y0 : box.y0,
		           c.x0 < box.x1 ? c.x0 : box.x1, c.y1 < box.y1 ? c.y1 : box.y1 }) &&
		       boxes_cover(r + i + 1, count - i - 1, (struct later_box){ c.x1 > box.x0 ? c.x1 : box.x0, c.y0 > box.y0 ? c.y0 : box.y0,
		           box.x1, c.y1 < box.y1 ? c.y1 : box.y1 });
	}
	return false;
}

/* ---- textures -------------------------------------------------------------------------------------- */

/* The filters and edges in a byte: smaller (3 bits), larger (1), across (2), down (2). 0: as a new texture has them. */
static const GLenum later_min[] = { 0x2702, 0x2600, 0x2601, 0x2700, 0x2701, 0x2703 };  /* (the first: the default) */
static const GLenum later_mag[] = { 0x2601, 0x2600 };
static const GLenum later_wrap[] = { 0x2901, 0x812f, 0x8370 };

static struct later_texture *
later_texture(GLuint name)
{
	return name != 0 && name < LATER_TEXTURES ? &later.textures[name] : NULL;
}

/* glTexParameteri on the texture bound: true if it is kept here (Mesa is told when it is drawn with). */
static bool
later_parameter(struct eagl *e, GLenum target, GLenum name, GLint value)
{
	struct later_texture *t = later_for(e) && target == GL_TEXTURE_2D && e->unit < 8 ? later_texture(e->bound[e->unit]) : NULL;
	unsigned shift, bits, count, code;
	const GLenum *values;

	if (t == NULL) {
		return false;
	}
	switch (name) {
	case 0x2801: values = later_min, count = 6, shift = 0, bits = 7; break;
	case 0x2800: values = later_mag, count = 2, shift = 3, bits = 1; break;
	case 0x2802: values = later_wrap, count = 3, shift = 4, bits = 3; break;
	case 0x2803: values = later_wrap, count = 3, shift = 6, bits = 3; break;
	default: return false;
	}
	for (code = 0; code < count && values[code] != (GLenum)value; code++) {
	}
	if (code == count) {
		return false;
	}
	t->given = (uint8_t)((t->given & ~(bits << shift)) | (code << shift));
	return true;
}

/* The texture bound to the unit in use is to have these. */
static void
later_apply_parameters(struct later_texture *t, uint8_t code)
{
	uint8_t change = (uint8_t)(t->applied ^ code);

	if (change & 7) {
		glTexParameteri(GL_TEXTURE_2D, 0x2801, (GLint)later_min[code & 7]);
	}
	if (change & 8) {
		glTexParameteri(GL_TEXTURE_2D, 0x2800, (GLint)later_mag[code >> 3 & 1]);
	}
	if (change & 0x30) {
		glTexParameteri(GL_TEXTURE_2D, 0x2802, (GLint)later_wrap[code >> 4 & 3]);
	}
	if (change & 0xc0) {
		glTexParameteri(GL_TEXTURE_2D, 0x2803, (GLint)later_wrap[code >> 6 & 3]);
	}
	t->applied = code;
}

/* A texture is given a size (and maybe pixels), or a surface: whatever waits and names it comes first. */
static void
later_touch(struct eagl *e, GLuint name, unsigned why)
{
	struct later_texture *t = later_texture(name);

	if (later.count != 0 && (t == NULL || t->waiting != 0)) {
		later_run(e, why);
	}
	if (t != NULL && t->held != 0) {
		later_give_back(e, name);
	}
	later_real(e, name);
}

static void
later_size(GLuint name, GLsizei width, GLsizei height, bool plain, bool image)
{
	struct later_texture *t = later_texture(name);

	if (t != NULL) {
		t->width = (uint16_t)(width < 65536 ? width : 0);
		t->height = (uint16_t)(height < 65536 ? height : 0);
		t->plain = plain;
		t->image = image;
	}
}

static void
later_forget(GLuint name)
{
	struct later_texture *t = later_texture(name);

	if (t != NULL) {
		memset(t, 0, sizeof(*t));
	}
}

/* ---- programs --------------------------------------------------------------------------------------- */

static struct later_program *
later_program(GLuint name)
{
	static unsigned last;

	if (last < later.program_count && later.programs[last].name == name) {
		return &later.programs[last];
	}
	for (unsigned i = 0; i < later.program_count; i++) {
		if (later.programs[i].name == name) {
			last = i;
			return &later.programs[i];
		}
	}
	return NULL;
}

static unsigned
later_occurs(const char *text, const char *word)
{
	unsigned count = 0;
	size_t length = strlen(word);

	for (const char *at = text; (at = strstr(at, word)) != NULL; at += length) {
		count++;
	}
	return count;
}

/* Is it one of those that round corners, or a plain copy? */
static void
later_shapes(struct later_program *p, const char *fragment)
{
	const char *shape = strstr(fragment, "Image(highp vec2 uv)"), *body = strstr(fragment, "void main(");
	char text[96], name[32];
	size_t length = 0;

	if (body == NULL || strstr(body, "noise") != NULL) {
		return;
	}
	p->copies = strstr(body, "lowp vec4 s0 = texture2D(texture0, texcoord0_0);") != NULL && strstr(body, "gl_FragData[0] = s0;") != NULL &&
	    later_occurs(body, ";") == 2;
	if (shape == NULL || shape > body) {
		return;
	}
	while (shape > fragment && shape[-1] != ' ' && length < sizeof(name) - 1) {
		shape--;
		length++;
	}
	snprintf(name, sizeof(name), "%.*s", (int)length, shape);
	p->shape = 5381;
	for (const char *at = shape; at < body; at++) {
		p->shape = p->shape * 33 + (uint8_t)*at;
	}
	snprintf(text, sizeof(text), "lowp vec4 s0 = %sImage(tc0_0);", name);
	p->inside = strstr(body, text) != NULL && strstr(body, "clamp(texcoord0_0, coord_arg.xy, coord_arg.zw)") != NULL &&
	    strstr(body, "gl_FragData[0] = s0;") != NULL && later_occurs(body, ";") == 3;
	snprintf(text, sizeof(text), "lowp vec4 s1 = %sImage(tc1_0);", name);
	p->outside = strstr(body, text) != NULL && strstr(body, "clamp(texcoord1_0, coord_arg.xy, coord_arg.zw)") != NULL &&
	    strstr(body, "lowp vec4 s0 = texture2D(texture0, texcoord0_0);") != NULL &&
	    strstr(body, "gl_FragData[0] = color * s0 * (1.0 - s1.a);") != NULL && later_occurs(body, ";") == 4;
}

/* A program is linked: what it reads, and where, by its text. */
static void
later_linked(struct eagl *e, GLuint name)
{
	const char *vertex = "", *fragment = "";
	struct later_program *p = later_program(name);
	GLuint shaders[4];
	GLsizei count = 0;
	const char *behind;

	if (!later.on) {
		return;
	}
	if (p == NULL) {
		if (later.program_count == LATER_PROGRAMS) {
			return;
		}
		p = &later.programs[later.program_count++];
	}
	memset(p, 0, sizeof(*p));
	p->name = name;
	glGetAttachedShaders(name, 4, &count, shaders);
	for (GLsizei i = 0; i < count; i++) {
		const char *text = e->sources[shaders[i] % 256];        /* (as CoreAnimation wrote it) */

		if (text == NULL) {
			return;
		}
		*(e->fragment[shaders[i] % 256] ? &fragment : &vertex) = text;
	}
	p->texmat[0] = (int8_t)glGetUniformLocation(name, "texmat0");
	p->texmat[1] = (int8_t)glGetUniformLocation(name, "texmat1");
	p->texmat_behind = (int8_t)glGetUniformLocation(name, "texmatD");
	p->offset = (int8_t)glGetUniformLocation(name, "offset");
	p->clamp = (int8_t)glGetUniformLocation(name, "coord_arg");
	if (!tight_plain_position(vertex) || strstr(fragment, "discard") != NULL || strstr(fragment, "gl_FragCoord") != NULL ||
	    strstr(fragment, "gl_LastFragData") != NULL || strstr(fragment, "FragData[1]") != NULL) {
		return;
	}
	for (unsigned unit = 0; unit < 4; unit++) {
		char sampler[16], text[64];

		snprintf(sampler, sizeof(sampler), "texture%u", unit);
		snprintf(text, sizeof(text), "%s;", sampler);   /* (its declaration; "texture2" alone is in "texture2D") */
		p->reads[unit] = READS_NOT;
		if (strstr(fragment, text) == NULL) {
			continue;
		}
		p->reads[unit] = READS_ANYWHERE;
		if (strstr(vertex, "offset[") != NULL) {
			/* a blur: samples around the corner's place, which offset[] says */
			if (unit == 0 && p->texmat[0] >= 0 && p->offset >= 0) {
				p->reads[unit] = READS_BLUR;
				p->movable[unit] = true;
			}
			continue;
		}
		if (strstr(vertex, "texcoord0_0 = vertex_texcoord0 * texmat0.xy + texmat0.zw;") == NULL ||
		    strstr(vertex, "texcoord1_0 = vertex_texcoord1 * texmat1.xy + texmat1.zw;") == NULL ||
		    strstr(vertex, "texcoordD = vec3(gl_Position.xy * texmatD.xy + texmatD.zw * gl_Position.w, gl_Position.w);") == NULL) {
			continue;
		}
		/* each texture is sampled once, or it is left at ANYWHERE */
		snprintf(text, sizeof(text), "(%s, ", sampler);
		if (later_occurs(fragment, text) != 1) {
			continue;
		}
		for (unsigned k = 0; k < 2; k++) {
			char place[24], clamped[24];

			snprintf(place, sizeof(place), "%stexcoord%u_0)", text, k);
			snprintf(clamped, sizeof(clamped), "%stc%u_0)", text, k);
			if (strstr(fragment, place) != NULL || strstr(fragment, clamped) != NULL) {
				char used[24];

				p->reads[unit] = (uint8_t)(READS_CORNER0 + k);
				snprintf(used, sizeof(used), "texcoord%u_0", k);
				/* (its declaration and this one use: nothing else depends on the place) */
				p->movable[unit] = later_occurs(fragment, used) == 2 && p->texmat[k] >= 0;
				if (strstr(fragment, clamped) != NULL) {
					char held[80];

					/* (the box it is held to is moved with it, if that is all the box is for) */
					snprintf(held, sizeof(held), "tc%u_0 = clamp(texcoord%u_0, coord_arg.xy, coord_arg.zw);", k, k);
					snprintf(used, sizeof(used), "tc%u_0", k);
					p->movable[unit] &= strstr(fragment, held) != NULL && later_occurs(fragment, "coord_arg") == 3 &&
					    later_occurs(fragment, used) == 2 && p->clamp >= 0;
					p->clamped[unit] = true;
				}
			}
		}
		snprintf(text, sizeof(text), "texture2DProj(%s, texcoordD)", sampler);
		if ((behind = strstr(fragment, text)) != NULL) {
			p->reads[unit] = READS_BEHIND;
			p->movable[unit] = later_occurs(fragment, "texcoordD") == 2 && p->texmat_behind >= 0;
		}
	}
	later_shapes(p, fragment);
	p->edges = strstr(fragment, "Image(highp vec2 uv)") != NULL || strstr(fragment, "fwidth") != NULL || strstr(fragment, "dFdx") != NULL;
	p->places[0] = strstr(fragment, "texcoord0_0") != NULL || p->reads[0] == READS_BLUR;
	p->places[1] = strstr(fragment, "texcoord1_0") != NULL;
	p->followed = true;
}

/* The program of ours for draws CoreAnimation makes with none; or it has been used otherwise, and its uniforms are not known. */
static void
later_ours(GLuint name, GLint place)
{
	struct later_program *p = later_program(name);

	if (!later.on) {
		return;
	}
	if (p == NULL) {
		if (later.program_count == LATER_PROGRAMS) {
			return;
		}
		p = &later.programs[later.program_count++];
	}
	memset(p, 0, sizeof(*p));
	p->name = name;
	p->texmat[0] = p->texmat[1] = p->texmat_behind = p->offset = p->clamp = -1;
	p->texmat[0] = (int8_t)place;
	p->reads[0] = READS_CORNER0;
	p->movable[0] = p->places[0] = true;
	p->followed = true;
}

static void
later_program_gone(GLuint name)
{
	struct later_program *p = later_program(name);

	if (p != NULL) {
		p->name = 0;            /* (what waits was drawn before: later_run()) */
	}
}

/* glUniform*: true if it is kept here. */
static bool
later_uniform(struct eagl *e, GLint location, unsigned kind, GLsizei count, const void *values)
{
	struct later_program *p = later_for(e) ? later_program(e->program) : NULL;
	struct later_value *u;

	if (location < 0) {
		return true;
	}
	if (p == NULL) {
		return false;
	}
	if (location >= LATER_UNIFORMS || count < 1 || (size_t)count * value_floats[kind] > LATER_FLOATS) {
		if (p->followed) {
			say("hakios-gl: later: program %u has a uniform at %d of %d values: it is not followed\n", p->name, location, count);
		}
		p->followed = false;
		return false;
	}
	u = &p->given[location];
	u->kind = (uint8_t)kind;
	u->count = (uint8_t)count;
	memcpy(u->v, values, (size_t)count * value_floats[kind] * sizeof(float));
	return true;
}

static void
later_apply_uniform(struct later_program *p, GLint location, unsigned kind, unsigned count, const float *v)
{
	struct later_value *had = &p->applied[location];
	size_t size = count * value_floats[kind] * sizeof(float);

	if (had->kind == kind && had->count == count && memcmp(had->v, v, size) == 0) {
		return;
	}
	had->kind = (uint8_t)kind;
	had->count = (uint8_t)count;
	memcpy(had->v, v, size);
	switch (kind) {
	case VALUE_1F: glUniform1fv(location, (GLsizei)count, v); break;
	case VALUE_2F: glUniform2fv(location, (GLsizei)count, v); break;
	case VALUE_3F: glUniform3fv(location, (GLsizei)count, v); break;
	case VALUE_4F: glUniform4fv(location, (GLsizei)count, v); break;
	case VALUE_1I: glUniform1i(location, *(const GLint *)v); break;
	case VALUE_M4: glUniformMatrix4fv(location, (GLsizei)count, 0, v); break;
	default: break;
	}
}

/* Before something is drawn at once: Mesa's uniforms of the program in use, and the filters of what is bound, as given. */
static void
later_catch_up(struct eagl *e)
{
	struct later_program *p = later_for(e) ? later_program(e->program) : NULL;
	unsigned unit = e->unit;

	if (!later_for(e)) {
		return;
	}
	for (GLint i = 0; p != NULL && i < LATER_UNIFORMS; i++) {
		if (p->given[i].kind != VALUE_NONE) {
			later_apply_uniform(p, i, p->given[i].kind, p->given[i].count, p->given[i].v);
		}
	}
	for (unsigned i = 0; i < 4; i++) {
		struct later_texture *t = later_texture(e->bound[i]);

		if (t != NULL && t->given != t->applied) {
			if (unit != i) {
				glActiveTexture(GL_TEXTURE0 + i);
				unit = i;
			}
			later_apply_parameters(t, t->given);
		}
	}
	if (unit != e->unit) {
		glActiveTexture(GL_TEXTURE0 + e->unit);
	}
}

/* ---- CoreAnimation's state -------------------------------------------------------------------------- */

static void
later_state(void)
{
	GLint value = 0;

	if (later.state_known) {
		return;
	}
	later.state_known = true;
	later.blend = glIsEnabled(GL_BLEND);
	later.scissor = glIsEnabled(GL_SCISSOR_TEST);
	glGetIntegerv(0x0ba2 /* GL_VIEWPORT */, later.view);
	glGetIntegerv(GL_SCISSOR_BOX, later.box);
	glGetIntegerv(0x80c9 /* GL_BLEND_SRC_RGB */, &value);
	later.source = (GLenum)value;
	glGetIntegerv(0x80c8 /* GL_BLEND_DST_RGB */, &value);
	later.destination = (GLenum)value;
	for (GLuint i = 0; i < 8; i++) {
		glGetVertexAttribiv(i, 0x8622 /* GL_VERTEX_ATTRIB_ARRAY_ENABLED */, &value);
		later.arrays[i].on = value != 0;
		glGetVertexAttribiv(i, 0x886a /* GL_VERTEX_ATTRIB_ARRAY_NORMALIZED */, &value);
		later.arrays[i].normalized = value != 0;
	}
}

/* May what waits be drawn after this is turned on or off? (Dithering: the V3D has none for eight bits a colour.) */
static inline bool
later_capability_counts(GLenum what)
{
	return what != GL_BLEND && what != GL_SCISSOR_TEST && what != 0x0bd0 /* GL_DITHER */;
}

/* glEnable, glDisable. */
static void
later_capability(struct eagl *e, GLenum what, bool on)
{
	unsigned bit;

	if (!later_for(e)) {
		return;
	}
	switch (what) {
	case GL_BLEND: later.blend = on; return;
	case GL_SCISSOR_TEST: later.scissor = on; return;
	case 0x0bd0 /* GL_DITHER */: return;
	case 0x0b44 /* GL_CULL_FACE */: bit = 1; break;
	case 0x0b71 /* GL_DEPTH_TEST */: bit = 2; break;
	case 0x0b90 /* GL_STENCIL_TEST */: bit = 4; break;
	default: bit = 8; break;
	}
	later.odd = on ? later.odd | bit : later.odd & ~bit;
}

/* ---- a draw is written down ------------------------------------------------------------------------- */

/* Its corner rectangles: true if it is made of nothing but upright ones, seen from straight ahead. */
struct later_corner { float x, y, w, u[2], v[2]; };         /* (in pixels; u, v: the two places in textures) */

static bool
later_rectangle(const struct later_corner c[6], struct later_corner low_high[2])
{
	float x0 = c[0].x, x1 = c[0].x, y0 = c[0].y, y1 = c[0].y;
	unsigned seen[2] = { 0, 0 };
	const struct later_corner *at[4] = { NULL, NULL, NULL, NULL };

	for (unsigned i = 0; i < 6; i++) {
		if (c[i].w < 0.9999f || c[i].w > 1.0001f) {
			return false;
		}
		x0 = c[i].x < x0 ? c[i].x : x0;
		x1 = c[i].x > x1 ? c[i].x : x1;
		y0 = c[i].y < y0 ? c[i].y : y0;
		y1 = c[i].y > y1 ? c[i].y : y1;
	}
	if (x1 - x0 < .01f || y1 - y0 < .01f) {
		return false;
	}
	/* (the last digits of a corner are not the same in all that share it) */
	for (unsigned i = 0; i < 6; i++) {
		unsigned right = x1 - c[i].x < .002f, high = y1 - c[i].y < .002f;

		if ((!right && c[i].x - x0 > .002f) || (!high && c[i].y - y0 > .002f)) {
			return false;
		}
		seen[i / 3] |= 1u << (right + 2 * high);
		at[right + 2 * high] = &c[i];
	}
	/* two triangles, each without one corner, and those two are opposite */
	if (!((seen[0] ^ 15) == 1 && (seen[1] ^ 15) == 8) && !((seen[0] ^ 15) == 8 && (seen[1] ^ 15) == 1) &&
	    !((seen[0] ^ 15) == 2 && (seen[1] ^ 15) == 4) && !((seen[0] ^ 15) == 4 && (seen[1] ^ 15) == 2)) {
		return false;
	}
	for (unsigned k = 0; k < 2; k++) {
		const float u = 1e-4f * fabsf(at[3]->u[k] - at[0]->u[k]), v = 1e-4f * fabsf(at[3]->v[k] - at[0]->v[k]);

		if (fabsf(at[0]->u[k] - at[2]->u[k]) > u || fabsf(at[1]->u[k] - at[3]->u[k]) > u || fabsf(at[0]->v[k] - at[1]->v[k]) > v ||
		    fabsf(at[2]->v[k] - at[3]->v[k]) > v) {
			return false;
		}
	}
	low_high[0] = *at[0];
	low_high[1] = *at[3];
	return true;
}

/* From pixels p0 up to p1 of something x0 to x1 wide, whose places go from t0 to t1 (texels): the texels read. */
static void
later_texels(float x0, float x1, float t0, float t1, int p0, int p1, float around, bool linear, int *from, int *to)
{
	float a = x1 > x0 ? (t1 - t0) / (x1 - x0) : 0, first = t0 + ((float)p0 + .5f - x0) * a, last = t0 + ((float)p1 - .5f - x0) * a;
	float low = (first < last ? first : last) - around, high = (first < last ? last : first) + around;

	if (linear) {
		/* (a place in the middle of a texel is that texel's alone; the V3D knows 256 places between two) */
		*from = (int)floorf(low - .5f + 1.f / 128);
		*to = (int)ceilf(high - .5f - 1.f / 128) + 1;
	} else {
		*from = (int)floorf(low - 1.f / 128);
		*to = (int)floorf(high + 1.f / 128) + 1;
	}
}

/* What a draw reads of the texture on a unit. */
static struct later_box
later_reads(struct later_op *op, unsigned unit, struct later_texture *t, const struct later_corner *corners, unsigned count,
    const struct later_corner (*rects)[2], unsigned rect_count, const struct later_program *p)
{
	const struct later_box all = { 0, 0, t->width, t->height }, everything = { 0, 0, 65536, 65536 };
	const float *m, *offset;
	unsigned how = p->reads[unit], k = how == READS_CORNER1 ? 1 : 0;
	struct later_box box = { 0, 0, 0, 0 };
	bool linear = (op->read[unit].code & 7) != 1 || (op->read[unit].code & 8) == 0;
	float around[2] = { 0, 0 }, w = t->width, h = t->height;
	struct later_box out;

	if (t->width == 0) {
		return everything;
	}
	if (how == READS_ANYWHERE || (op->read[unit].code & 0xf0) != 0x50) {
		return all;                     /* (or it goes on past the edges in some other way than with the edge's colour) */
	}
	if (how == READS_BEHIND) {
		/* by the place on the target: that from -1 to 1 times texmatD */
		m = p->given[p->texmat_behind].v;
		box.x0 = op->box.x0, box.x1 = op->box.x1, box.y0 = op->box.y0, box.y1 = op->box.y1;
		for (unsigned axis = 0; axis < 2; axis++) {
			float size = axis == 0 ? w : h, half = (float)op->view[2 + axis] * .5f, start = (float)op->view[axis];
			float a = m[axis] * size / half, b = (m[2 + axis] - m[axis]) * size - start * a;
			int from, to, p0 = axis == 0 ? box.x0 : box.y0, p1 = axis == 0 ? box.x1 : box.y1;

			later_texels(0, 1, b, a + b, p0, p1, 0, linear, &from, &to);
			if (axis == 0) {
				out.x0 = from, out.x1 = to;
			} else {
				out.y0 = from, out.y1 = to;
			}
		}
		return out;
	}
	m = p->given[p->texmat[k]].v;
	if (how == READS_BLUR) {
		const struct later_value *o = &p->given[p->offset];

		offset = o->v;
		for (unsigned i = 0; i < o->count; i++) {
			float dx = fabsf(offset[2 * i]) * w, dy = fabsf(offset[2 * i + 1]) * h;

			around[0] = dx > around[0] ? dx : around[0];
			around[1] = dy > around[1] ? dy : around[1];
		}
	}
	if (rect_count != 0) {
		for (unsigned i = 0; i < rect_count; i++) {
			const struct later_corner *a = &rects[i][0], *b = &rects[i][1];
			struct later_box part = box_common(op->rect[i], op->box);

			if (box_empty(part)) {
				continue;
			}
			later_texels(a->x, b->x, (a->u[k] * m[0] + m[2]) * w, (b->u[k] * m[0] + m[2]) * w, part.x0, part.x1, around[0], linear,
			    &out.x0, &out.x1);
			later_texels(a->y, b->y, (a->v[k] * m[1] + m[3]) * h, (b->v[k] * m[1] + m[3]) * h, part.y0, part.y1, around[1], linear,
			    &out.y0, &out.y1);
			box = box_both(box, out);
		}
		return box;
	}
	for (unsigned i = 0; i < count; i++) {
		float x = (corners[i].u[k] * m[0] + m[2]) * w, y = (corners[i].v[k] * m[1] + m[3]) * h;

		out = (struct later_box){ (int)floorf(x - around[0]) - 1, (int)floorf(y - around[1]) - 1, (int)ceilf(x + around[0]) + 1,
			(int)ceilf(y + around[1]) + 1 };
		box = i == 0 ? out : box_both(box, out);
	}
	return box;
}

/* Which layout the arrays have: they are all in one, a corner after the other. The lowest of them, or NULL. */
static const uint8_t *
later_layout_of(struct eagl *e, unsigned *which)
{
	struct later_layout l;
	const uint8_t *low = NULL;

	memset(&l, 0, sizeof(l));
	for (unsigned i = 0; i < 8; i++) {
		if (later.arrays[i].on) {
			const uint8_t *at = e->arrays[i].pointer;

			if (at == NULL || e->arrays[i].stride == 0 || (l.stride != 0 && (unsigned)e->arrays[i].stride != l.stride)) {
				return NULL;
			}
			l.stride = (unsigned)e->arrays[i].stride;
			low = low == NULL || at < low ? at : low;
		}
	}
	if (low == NULL || l.stride > 256) {
		return NULL;
	}
	for (unsigned i = 0; i < 8; i++) {
		if (later.arrays[i].on) {
			size_t offset = (size_t)((const uint8_t *)e->arrays[i].pointer - low);

			if (offset >= l.stride) {
				return NULL;
			}
			l.a[i].on = true;
			l.a[i].normalized = later.arrays[i].normalized;
			l.a[i].size = (uint8_t)e->arrays[i].size;
			l.a[i].type = e->arrays[i].type;
			l.a[i].offset = (uint16_t)offset;
		}
	}
	for (unsigned i = 0; i < later.layout_count; i++) {
		if (memcmp(&later.layouts[i], &l, sizeof(l)) == 0) {
			*which = i;
			return low;
		}
	}
	if (later.layout_count == 8) {
		return NULL;
	}
	*which = later.layout_count;
	later.layouts[later.layout_count++] = l;
	return low;
}

static struct later_op *
later_new(struct eagl *e)
{
	struct later_texture *t = later_texture(e->colour);
	struct later_op *op;

	if (!later_for(e) || later.paused || later.separate || later.odd != 0 || t == NULL || t->width == 0 || e->framebuffer == 0) {
		return NULL;
	}
	if (later.count == LATER_OPS || later.vertex_used > LATER_VERTICES - 65536 || later.index_used > LATER_INDICES - 4096 ||
	    later.value_used > LATER_VALUES - LATER_UNIFORMS * LATER_FLOATS) {
		later_run(e, LATER_FULL);
	}
	later_state();
	op = &later.ops[later.count];
	memset(op, 0, sizeof(*op));
	op->slot = -1;
	for (unsigned i = 0; i < 4; i++) {
		op->read[i].slot = -1;
	}
	op->framebuffer = e->framebuffer;
	op->texture = e->colour;
	op->width = t->width;
	op->height = t->height;
	op->flush = later.flushes;
	return op;
}

static void
later_keep(struct later_op *op)
{
	later_texture(op->texture)->waiting++;
	for (unsigned i = 0; i < 4; i++) {
		if (op->read[i].texture != 0) {
			later_texture(op->read[i].texture)->waiting++;
		}
	}
	later.count++;
}

/*
 * glClear, the colour alone: box is what is left of it to do (tight_clear()), all: the whole texture is that colour after
 * it. False: not followed.
 */
static bool
later_clear(struct eagl *e, const GLint box[4], bool all, const float colour[4])
{
	struct later_op *op = later_new(e);

	if (op == NULL) {
		return false;
	}
	op->clear = true;
	op->box = box_common((struct later_box){ box[0], box[1], box[0] + box[2], box[1] + box[3] },
	    (struct later_box){ 0, 0, op->width, op->height });
	op->kills = all ? (struct later_box){ 0, 0, op->width, op->height } : op->box;
	op->rects = 1;
	op->rect[0] = op->box;
	memcpy(op->colour, colour, sizeof(op->colour));
	later_keep(op);
	return true;
}

/* A draw that cannot wait: false, and the first few times where that was found. */
#define LATER_NO(e)     later_refused(e, __LINE__)
static bool
later_refused(struct eagl *e, int line)
{
	static struct { int line; GLuint program; unsigned count; } said[32];

	later.refused[line % 64]++;
	for (unsigned i = 0; later_for(e) && i < 32; i++) {
		if (said[i].count == 0) {
			said[i].line = line;
			said[i].program = e->program;
			say("hakios-gl: later: a draw with program %u is not followed (later.h:%d)\n", e->program, line);
		}
		if (said[i].line == line && said[i].program == e->program) {
			said[i].count++;
			break;
		}
	}
	return false;
}

/* Which rectangles it reads of the texture on unit 0. */
static void
later_take_parts(struct later_op *op, const struct later_corner *corners, unsigned count, const struct later_corner (*rects)[2],
    const struct later_program *p)
{
	struct later_texture *t = later_texture(op->read[0].texture);

	if (count % 6 != 0 || count > 6 * 16 || later.part_used + count / 6 > LATER_PARTS) {
		return;
	}
	op->part = (uint16_t)later.part_used;
	op->part_count = (uint8_t)(count / 6);
	for (unsigned i = 0; i < op->part_count; i++) {
		struct later_op one;

		if (op->rects == 0) {
			later.parts[later.part_used++] = later_reads(op, 0, t, corners + 6 * i, 6, NULL, 0, p);
			continue;
		}
		one = *op;
		one.rect[0] = op->rect[i];
		later.parts[later.part_used++] = later_reads(&one, 0, t, corners + 6 * i, 6, rects + i, 1, p);
	}
}

/*
 * How CoreAnimation rounds the corners of something it draws: it copies what is behind them out of the picture, draws the
 * thing, takes from its corners what is outside the shape (what is there times how much of the pixel is inside), and adds
 * the copy times the rest. Each application's icon on the Home screen, twelve of them, and none can be begun before the
 * picture so far has been stored, for the copy.
 *
 * The same comes of it without a copy, by the picture's fourth channel, which the display does not look at (and which
 * CoreAnimation leaves at anything: a half, behind the row of applications). How much of each pixel is inside is written
 * there first, by the same draw, and the thing is drawn over what is behind by that.
 *
 * Here: is op the last of such four? (What is needed of each is noted as it comes; it is changed in later_round().)
 */
static struct later_corners { unsigned at, rects; struct later_corner rect[4][2]; float within[4]; } later_copy = { .at = ~0u }, later_mask = { .at = ~0u };

static void
later_rounds(struct later_op *op, const uint8_t *vertices, const struct later_corner (*rects)[2])
{
	const struct later_program *p = op->program;
	const struct later_op *a, *b, *c;
	const struct later_layout *l = &later.layouts[op->layout];
	const float *m0 = p->texmat[0] >= 0 ? p->given[p->texmat[0]].v : NULL, *m1 = p->texmat[1] >= 0 ? p->given[p->texmat[1]].v : NULL;
	unsigned n = later.count;
	const float w = later_texture(op->read[0].texture != 0 ? op->read[0].texture : op->texture)->width;
	const float h = later_texture(op->read[0].texture != 0 ? op->read[0].texture : op->texture)->height;

	if (op->rects == 0 || op->rects > 4 || !(p->copies || p->inside || p->outside) || m0 == NULL) {
		return;
	}
	if (p->copies || p->inside) {
		struct later_corners *to = p->copies ? &later_copy : &later_mask;

		to->at = n;
		to->rects = op->rects;
		if (p->inside) {
			memcpy(to->within, p->given[p->clamp].v, sizeof(to->within));
		}
		for (unsigned i = 0; i < op->rects; i++) {
			for (unsigned k = 0; k < 2; k++) {
				to->rect[i][k] = rects[i][k];
				/* (where in its texture, in texels; in the shape as it is) */
				to->rect[i][k].u[0] = (rects[i][k].u[0] * m0[0] + m0[2]) * (p->copies ? w : 1);
				to->rect[i][k].v[0] = (rects[i][k].v[0] * m0[1] + m0[3]) * (p->copies ? h : 1);
			}
		}
		return;
	}
	if (n < 3 || later_copy.at != n - 3 || later_mask.at != n - 1 || m1 == NULL || !op->blend || op->source != 1 || op->destination != 1 ||
	    later_mask.rects != op->rects) {
		return;
	}
	a = &later.ops[n - 3];
	b = &later.ops[n - 2];
	c = &later.ops[n - 1];
	if (a->clear || b->clear || c->clear || a->blend || b->blend || !c->blend || b->itself || c->source != 0 || c->destination != 0x302 ||
	    a->texture != op->read[0].texture || a->read[0].texture != op->texture || b->texture != op->texture || c->texture != op->texture ||
	    !later_texture(op->texture)->image || p->shape != c->program->shape || b->rects != 1 || !box_holds(b->kills, b->box) ||
	    !box_holds(b->box, op->box) || !box_holds(b->box, c->box) || memcmp(c->view, op->view, sizeof(op->view)) != 0) {
		return;
	}
	for (unsigned i = 0; i < 4; i++) {
		if (b->read[i].texture == op->texture || b->read[i].texture == a->texture) {
			return;
		}
	}
	if (memcmp(later_mask.within, p->given[p->clamp].v, sizeof(later_mask.within)) != 0 || !l->a[1].on) {
		return;
	}
	for (unsigned i = 0; i < op->vertex_bytes / l->stride; i++) {
		static const float ones[4] = { 1, 1, 1, 1 };
		static const uint16_t halves[4] = { 0x3c00, 0x3c00, 0x3c00, 0x3c00 };
		const uint8_t *colour = vertices + i * l->stride + l->a[1].offset;
		const unsigned size = l->a[1].size;

		/* (white: it lays the copy there as it is) */
		if (!(l->a[1].type == GL_FLOAT && memcmp(colour, ones, size * 4) == 0) &&
		    !(l->a[1].type == 0x140b /* half floats */ && memcmp(colour, halves, size * 2) == 0) &&
		    !(l->a[1].type == 0x1401 && l->a[1].normalized && memcmp(colour, "\377\377\377\377", size) == 0)) {
			return;
		}
	}
	for (unsigned i = 0; i < op->rects; i++) {
		const struct later_corner *low = &rects[i][0], *high = &rects[i][1];
		bool found = false;

		if (memcmp(&op->rect[i], &c->rect[i], sizeof(op->rect[i])) != 0) {
			return;
		}
		for (unsigned k = 0; k < 2; k++) {
			const struct later_corner *at = &rects[i][k], *in = &later_mask.rect[i][k];

			if (fabsf(at->x - in->x) > .01f || fabsf(at->y - in->y) > .01f || fabsf(at->u[1] * m1[0] + m1[2] - in->u[0]) > .001f ||
			    fabsf(at->v[1] * m1[1] + m1[3] - in->v[0]) > .001f) {
				return;
			}
		}
		/* what it lays there is what was there */
		for (unsigned k = 0; k < later_copy.rects && !found; k++) {
			const struct later_corner *f = &later_copy.rect[k][0], *g = &later_copy.rect[k][1];
			const float x0 = (low->u[0] * m0[0] + m0[2]) * w, y0 = (low->v[0] * m0[1] + m0[3]) * h;
			const float x1 = (high->u[0] * m0[0] + m0[2]) * w, y1 = (high->v[0] * m0[1] + m0[3]) * h;
			const float sx = (g->u[0] - f->u[0]) / (g->x - f->x), sy = (g->v[0] - f->v[0]) / (g->y - f->y);

			found = x0 >= f->x - .01f && y0 >= f->y - .01f && x1 <= g->x + .01f && y1 <= g->y + .01f &&
			    fabsf(f->u[0] + (x0 - f->x) * sx - low->x) < .02f && fabsf(f->v[0] + (y0 - f->y) * sy - low->y) < .02f &&
			    fabsf(f->u[0] + (x1 - f->x) * sx - high->x) < .02f && fabsf(f->v[0] + (y1 - f->y) * sy - high->y) < .02f;
		}
		if (!found) {
			return;
		}
	}
	op->rounds = true;
}

/* A draw, held to the box (x, y, wide, high). False: not followed. */
static bool
later_draw(struct eagl *e, GLenum mode, GLenum type, const void *indices, GLint first, GLsizei count, const GLint *held)
{
	static const GLfloat identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	struct later_program *p;
	struct later_op *op;
	struct later_corner corners[128];
	struct later_corner rects[LATER_RECTS][2];
	unsigned low = ~0u, high = 0, layout = 0;
	const uint8_t *from;
	const GLfloat *m = NULL;
	bool upright;

	if (!later_for(e) || held == NULL || mode != GL_TRIANGLES || count <= 0 || count > 128 || (indices != NULL && type != 0x1403)) {
		return LATER_NO(e);
	}
	if (e->program == 0) {
		/* CoreAnimation has no program for this one: the picture as it is (plain_draw_begin()) */
		struct later_texture *table = later_texture(e->bound[1]);

		if (ca_context != NULL || plain_draws != 1 || e->bound[0] == 0 || e->plain == 0 || e->bound[0] == e->colour ||
		    (table != NULL && table->height <= 1) || later_texture(e->bound[0]) == NULL || later_texture(e->bound[0])->width == 0 || (p = later_program(e->plain)) == NULL) {
			return LATER_NO(e);
		}
		p->given[e->plain_matrix].kind = VALUE_M4;
		p->given[e->plain_matrix].count = 1;
		memcpy(p->given[e->plain_matrix].v, e->matrix != NULL ? e->matrix : identity, sizeof(identity));
		p->given[e->plain_place].kind = VALUE_4F;
		p->given[e->plain_place].count = 1;
		p->given[e->plain_place].v[0] = 1.f / later_texture(e->bound[0])->width;
		p->given[e->plain_place].v[1] = 1.f / later_texture(e->bound[0])->height;
		p->given[e->plain_place].v[2] = p->given[e->plain_place].v[3] = 0;
		p->given[e->plain_textured].kind = VALUE_1F;
		p->given[e->plain_textured].count = 1;
		p->given[e->plain_textured].v[0] = 1;
		m = p->given[e->plain_matrix].v;
	} else {
		struct tight_program *t = tight_program_of(e, e->program);

		p = later_program(e->program);
		if (p == NULL || !p->followed || t == NULL || !t->plain || !t->matrix_set || t->position_at != 0) {
			return LATER_NO(e);
		}
		m = t->matrix;
	}
	if ((op = later_new(e)) == NULL || (from = later_layout_of(e, &layout)) == NULL) {
		return LATER_NO(e);
	}
	if (!later.arrays[0].on || !later.arrays[2].on || e->arrays[0].type != GL_FLOAT || e->arrays[2].type != GL_FLOAT ||
	    e->arrays[0].size < 2 || (later.arrays[3].on && e->arrays[3].type != GL_FLOAT)) {
		return LATER_NO(e);
	}
	for (unsigned unit = 0; unit < 4; unit++) {
		struct later_texture *t = later_texture(e->bound[unit]);

		if (p->reads[unit] == READS_NOT) {
			continue;
		}
		if (t == NULL) {
			return LATER_NO(e);
		}
		if (e->bound[unit] == e->colour) {
			/* (each pixel of its own place alone: CoreAnimation changes the colours of what is there) */
			if (p->reads[unit] != READS_BEHIND) {
				return LATER_NO(e);
			}
			op->itself = true;
		}
		op->read[unit].texture = e->bound[unit];
		op->read[unit].code = t->given;
	}
	/* the corners */
	for (GLsizei i = 0; i < count; i++) {
		unsigned v = indices != NULL ? ((const uint16_t *)indices)[i] : (unsigned)(first + i);

		low = v < low ? v : low;
		high = v > high ? v : high;
	}
	op->layout = layout;
	op->vertex_bytes = (high - low + 1) * later.layouts[layout].stride;
	if (op->vertex_bytes > 65536 - 256) {
		return LATER_NO(e);
	}
	op->program = p;
	op->mode = mode;
	op->count = (unsigned)count;
	op->blend = later.blend;
	op->source = later.source;
	op->destination = later.destination;
	memcpy(op->view, later.view, sizeof(op->view));
	op->box = (struct later_box){ held[0], held[1], held[0] + held[2], held[1] + held[3] };
	/* (corners start at a whole number of corners from the arena's start, so that the indices alone say where they are) */
	op->vertices = (later.vertex_used + later.layouts[layout].stride - 1) / later.layouts[layout].stride * later.layouts[layout].stride;
	memcpy(later.vertices + op->vertices, from + (size_t)low * later.layouts[layout].stride, op->vertex_bytes);
	op->indices = later.index_used;
	for (GLsizei i = 0; i < count; i++) {
		unsigned v = indices != NULL ? ((const uint16_t *)indices)[i] : (unsigned)(first + i);
		const uint8_t *at = from + (size_t)v * later.layouts[layout].stride;
		float place[4] = { 0, 0, 0, 1 }, clip[4], where[4] = { 0, 0, 0, 0 };

		memcpy(place, at + later.layouts[layout].a[0].offset, (size_t)e->arrays[0].size * 4);
		memcpy(where, at + later.layouts[layout].a[2].offset, 8);
		if (!p->places[0]) {
			where[0] = where[1] = 0;        /* (what is there then is anything) */
		}
		if (later.arrays[3].on && p->places[1]) {
			memcpy(where + 2, at + later.layouts[layout].a[3].offset, 8);
		}
		for (int r = 0; r < 4; r++) {
			clip[r] = m[r] * place[0] + m[4 + r] * place[1] + m[8 + r] * place[2] + m[12 + r] * place[3];
		}
		corners[i] = (struct later_corner){ (float)op->view[0] + (clip[0] / clip[3] + 1.f) * (float)op->view[2] * .5f,
			(float)op->view[1] + (clip[1] / clip[3] + 1.f) * (float)op->view[3] * .5f, clip[3],
			{ where[0], where[2] }, { where[1], where[3] } };
		later.indices[later.index_used + (unsigned)i] = (uint16_t)(op->vertices / later.layouts[layout].stride + v - low);
	}
	upright = count % 6 == 0 && count <= 6 * LATER_RECTS;
	for (unsigned i = 0; upright && i < (unsigned)count / 6; i++) {
		upright = later_rectangle(corners + 6 * i, rects[i]);
	}
	if (upright) {
		struct later_box most = { 0, 0, 0, 0 };

		/* (the box it is held to is a little larger than it) */
		op->rects = (unsigned)count / 6;
		for (unsigned i = 0; i < op->rects; i++) {
			most = box_both(most, (struct later_box){ (int)ceilf(rects[i][0].x - .51f), (int)ceilf(rects[i][0].y - .51f),
				(int)floorf(rects[i][1].x - .49f) + 1, (int)floorf(rects[i][1].y - .49f) + 1 });
		}
		op->box = box_common(op->box, most);
		for (unsigned i = 0; i < op->rects; i++) {
			op->rect[i] = box_common((struct later_box){ (int)ceilf(rects[i][0].x - .49f), (int)ceilf(rects[i][0].y - .49f),
				(int)floorf(rects[i][1].x - .51f) + 1, (int)floorf(rects[i][1].y - .51f) + 1 }, op->box);
			if (!op->blend) {
				/* (of several rectangles the largest: what one of them writes, all of it) */
				struct later_box whole = box_both(op->kills, op->rect[i]);

				if (boxes_cover(op->rect, i + 1, whole)) {
					op->kills = whole;
				} else if (box_area(op->rect[i]) > box_area(op->kills)) {
					op->kills = op->rect[i];
				}
			}
		}
	}
	for (unsigned unit = 0; unit < 4; unit++) {
		if (op->read[unit].texture != 0) {
			op->read[unit].box = later_reads(op, unit, later_texture(op->read[unit].texture), corners, (unsigned)count,
			    (const struct later_corner (*)[2])rects, op->rects, p);
		}
	}
	if (op->read[0].texture != 0 && !op->itself && later_texture(op->read[0].texture)->image && later_texture(op->read[0].texture)->waiting != 0) {
		later_take_parts(op, corners, (unsigned)count, (const struct later_corner (*)[2])rects, p);
	}
	later_rounds(op, later.vertices + op->vertices, (const struct later_corner (*)[2])rects);
	if (p->copies && op->rects == 1 && !op->itself && box_area(op->rect[0]) == box_area(op->box) && !later_texture(op->read[0].texture)->image) {
		const struct later_corner *a = &rects[0][0], *b = &rects[0][1];
		const float *m = p->given[p->texmat[0]].v, w = later_texture(op->read[0].texture)->width, h = later_texture(op->read[0].texture)->height;
		const float x0 = (a->u[0] * m[0] + m[2]) * w - a->x, x1 = (b->u[0] * m[0] + m[2]) * w - b->x;
		const float y0 = (a->v[0] * m[1] + m[3]) * h - a->y, y1 = (b->v[0] * m[1] + m[3]) * h - b->y;

		op->copied_x = (int)roundf(x0);
		op->copied_y = (int)roundf(y0);
		op->copied = fabsf(x0 - (float)op->copied_x) < .004f && fabsf(x1 - (float)op->copied_x) < .004f &&
		    fabsf(y0 - (float)op->copied_y) < .004f && fabsf(y1 - (float)op->copied_y) < .004f && !(op->blend &&
		    (op->source != 1 || op->destination != 0x303));
	}
	/* its uniforms */
	for (unsigned i = 0; i < LATER_UNIFORMS; i++) {
		const struct later_value *u = &p->given[i];
		unsigned floats = u->count * (unsigned)value_floats[u->kind];

		if (u->kind == VALUE_NONE) {
			continue;
		}
		op->values[op->value_count].location = (uint8_t)i;
		op->values[op->value_count].kind = u->kind;
		op->values[op->value_count].count = u->count;
		op->values[op->value_count++].at = later.value_used;
		memcpy(later.values + later.value_used, u->v, floats * sizeof(float));
		later.value_used += floats;
	}
	later.vertex_used = op->vertices + op->vertex_bytes;
	later.index_used += (unsigned)count;
	later_keep(op);
	return true;
}

/* ---- the order --------------------------------------------------------------------------------------- */

/* What a read of a texture touches: clamped to the texture (past its edges it reads the edge). */
static struct later_box
later_touched(const struct later_read *r)
{
	const struct later_texture *t = later_texture(r->texture);
	struct later_box b = r->box;

	if (t->width == 0) {
		return b;
	}
	b.x0 = b.x0 < 0 ? 0 : b.x0 > t->width - 1 ? t->width - 1 : b.x0;
	b.y0 = b.y0 < 0 ? 0 : b.y0 > t->height - 1 ? t->height - 1 : b.y0;
	b.x1 = b.x1 > t->width ? t->width : b.x1 < 1 ? 1 : b.x1;
	b.y1 = b.y1 > t->height ? t->height : b.y1 < 1 ? 1 : b.y1;
	return b;
}

/* Corners are rounded by the picture's fourth channel (later_rounds()). */
static void
later_round(void)
{
	for (unsigned i = 3; i < later.count; i++) {
		if (later.ops[i].rounds) {
			struct later_op thing = later.ops[i - 2];

			later.ops[i].dead = true;
			later.ops[i - 2] = later.ops[i - 1];
			later.ops[i - 2].round = ROUND_MASK;
			later.ops[i - 2].box = thing.box;
			later.ops[i - 1] = thing;
			later.ops[i - 1].round = ROUND_FILL;
			later.ops[i - 1].blend = true;
			later.ops[i - 1].kills = (struct later_box){ 0, 0, 0, 0 };
			later.rounded_off++;
		}
	}
}

/*
 * What is written over before it is read is left out, from the end on: of each texture, the pixels that are written over
 * later, with nobody reading them in between.
 */
static void
later_leave_out(void)
{
	static struct { GLuint texture; unsigned count; struct later_box box[6]; } gone[64];
	unsigned textures = 0;

	for (unsigned i = later.count; i-- > 0;) {
		struct later_op *op = &later.ops[i];
		unsigned g, n;

		if (op->dead) {
			continue;
		}
		for (g = 0; g < textures && gone[g].texture != op->texture; g++) {
		}
		if (g == textures) {
			if (textures == 64) {
				return;
			}
			gone[g].texture = op->texture;
			gone[g].count = 0;
			textures++;
		}
		for (n = 0; n < gone[g].count && !box_holds(gone[g].box[n], op->box); n++) {
		}
		if (n < gone[g].count) {
			op->dead = true;
			later.dead++;
			continue;               /* (what it would have read, nobody needs from it) */
		}
		if (!box_empty(op->kills)) {
			for (n = 0; n < gone[g].count && !box_holds(op->kills, gone[g].box[n]); n++) {
			}
			if (n < gone[g].count) {
				gone[g].box[n] = op->kills;
			} else if (gone[g].count < 6) {
				gone[g].box[gone[g].count++] = op->kills;
			}
		}
		for (unsigned r = 0; r < 4; r++) {
			struct later_box b;

			if (op->read[r].texture == 0) {
				continue;
			}
			b = later_touched(&op->read[r]);
			for (g = 0; g < textures; g++) {
				if (gone[g].texture != op->read[r].texture) {
					continue;
				}
				for (n = 0; n < gone[g].count;) {
					if (box_meets(gone[g].box[n], b)) {
						gone[g].box[n] = gone[g].box[--gone[g].count];
					} else {
						n++;
					}
				}
			}
		}
	}
}

/*
 * A clear that is left out may be of pixels that no later clear counts as drawn (each clears what was drawn since the one
 * before, tight_clear()): the next one that is made clears them too.
 */
static void
later_owe_clears(void)
{
	for (unsigned i = 0; i < later.count; i++) {
		struct later_op *op = &later.ops[i];

		const struct later_box owed = op->slot >= 0 ? op->owed : op->box;

		if (!op->clear || (!op->dead && op->slot < 0 && op->twin == 0) || box_empty(owed)) {
			continue;
		}
		for (unsigned j = i + 1; j < later.count; j++) {
			struct later_op *next = &later.ops[j];

			if (next->texture != op->texture || next->dead || next->slot >= 0 || next->twin != 0) {
				continue;
			}
			if (next->clear && box_holds(next->kills, owed)) {
				next->box = box_both(next->box, owed);
				next->rect[0] = next->box;
				break;
			}
			if (box_holds(next->kills, owed)) {
				break;
			}
		}
	}
}

/* A place for a use of a texture, in the texture that takes the small uses of that one. */
static int
later_slot(GLuint texture, int width, int height, struct later_box box, unsigned shift)
{
	struct later_atlas *a = NULL;
	struct later_slot *s;
	int w = (box.x1 - box.x0) >> shift, h = (box.y1 - box.y0) >> shift, odd_x, odd_y;

	if (later.slot_count == LATER_OPS || w > (shift != 0 ? LATER_ATLAS : LATER_SLOT_W) || h > LATER_SLOT_H) {
		return -1;
	}
	for (unsigned i = 0; i < LATER_ATLASES; i++) {
		if (later.atlases[i].of == texture || later.atlases[i].of == 0) {
			a = &later.atlases[i];
			break;
		}
	}
	if (a == NULL) {
		return -1;
	}
	/* (moved by an even number of pixels: the GPU takes the slope of a shape's edge from two by two of them) */
	odd_x = shift == 0 ? (a->x ^ box.x0) & 1 : 0;
	odd_y = shift == 0 ? (a->y ^ box.y0) & 1 : 0;
	if (a->x + odd_x + w > LATER_ATLAS) {
		a->x = 0;
		a->y += a->high;
		a->high = 0;
		odd_x = shift == 0 ? box.x0 & 1 : 0;
		odd_y = shift == 0 ? (a->y ^ box.y0) & 1 : 0;
	}
	if (a->y + odd_y + h > LATER_ATLAS) {
		return -1;
	}
	a->of = texture;
	s = &later.slots[later.slot_count];
	s->atlas = (int)(a - later.atlases);
	s->x = a->x + odd_x;
	s->y = a->y + odd_y;
	s->box = box;
	s->width = width;
	s->height = height;
	s->shift = shift;
	s->of = 0;
	a->x += odd_x + w;
	a->high = odd_y + h > a->high ? odd_y + h : a->high;
	return (int)later.slot_count++;
}

/*
 * Large textures drawn at half or a quarter of their size.
 *
 * The wallpaper behind the Home screen's top row is blurred towards its lower edge. For that CoreAnimation draws it four
 * times as large as the screen or larger (scaled, its colours changed, copied), only to make it 16 times smaller next and blur
 * that; and what is blurred it draws large again, to lay it over the sharp one. Twice, for the wallpaper that goes and the one
 * that comes, each time the focus moves: 22 textures as large as the screen for one picture, 80 ms on the Pi.
 *
 * Here such a texture gets a smaller twin, which is drawn into and read instead of it:
 *   - at half its size, if all who read it make it four times smaller or more, or are themselves such a twin;
 *   - at a quarter, if besides it is drawn from such a twin, or if all that is drawn into it is something small made larger
 *     (six times and more).
 * Places in textures go from 0 to 1, whatever their size, so nothing else changes for those who draw and read.
 *
 * If the texture is not written over in the same picture, somebody might still read it later on: the twin is held for that, and is
 * read then instead of it; or, if the texture is to be drawn into as it is, it gets the twin's contents first, made larger.
 * In practice CoreAnimation writes over it or deletes it.
 */
static struct later_whole { GLuint texture; int width, height; unsigned first, shift; bool killed, able, smooth, read; unsigned next; uint8_t twin; int by; struct later_box drawn; } wholes[LATER_OPS];
static int16_t whole_of[LATER_OPS], whole_read[LATER_OPS][4];

static int
later_twin(int width, int height, unsigned shift)
{
	struct later_twin *t = NULL;
	int w = (width + (1 << shift) - 1) >> shift, h = (height + (1 << shift) - 1) >> shift;

	for (unsigned i = 0; i < LATER_TWINS; i++) {
		if (!later.twins[i].used && later.twins[i].of == 0 && later.twins[i].width == w && later.twins[i].height == h) {
			t = &later.twins[i];
			break;
		}
		if (!later.twins[i].used && later.twins[i].of == 0 && (t == NULL || (t->texture != 0 && later.twins[i].texture == 0))) {
			t = &later.twins[i];
		}
	}
	if (t == NULL) {
		return 0;
	}
	if (t->width != w || t->height != h) {
		if (t->texture != 0) {
			glDeleteTextures(1, &t->texture);
			glDeleteFramebuffers(1, &t->framebuffer);
			later_forget(t->texture);
		}
		t->texture = t->framebuffer = 0;        /* (made when it is drawn into) */
		t->width = w;
		t->height = h;
	}
	t->shift = shift;
	t->used = true;
	t->drawn = (struct later_box){ 0, 0, 0, 0 };
	return (int)(t - later.twins) + 1;
}

/* Is this read one of the little picture of noise that is laid over a gradient? */
static bool
later_noise(const struct later_read *r)
{
	const struct later_texture *t = later_texture(r->texture);

	return (r->code & 0xf0) == 0 && t->width <= 64 && t->height <= 64;
}

/*
 * A draw or a clear of a part of a texture, after which only that part is wanted (a small picture in the corner of what was a
 * large one): 1, or 2 if all of the texture is written over later on. 0: not so, or not known.
 */
static int
later_part_only(unsigned first)
{
	const struct later_op *op = &later.ops[first];
	const struct later_box all = { 0, 0, op->width, op->height };
	struct later_box drawn = box_both(op->kills, op->box), wide;

	if (op->blend || op->itself || box_empty(op->box) || box_area(drawn) * 4 > box_area(all)) {
		return 0;
	}
	for (unsigned j = first + 1; j < later.count; j++) {
		const struct later_op *b = &later.ops[j];

		if (b->dead) {
			continue;
		}
		/* (a blur looks a little further than what was drawn for it) */
		wide = (struct later_box){ drawn.x0 - 12, drawn.y0 - 12, drawn.x1 + 12, drawn.y1 + 12 };
		for (unsigned r = 0; r < 4; r++) {
			if (b->read[r].texture == op->texture && !box_holds(wide, later_touched(&b->read[r]))) {
				return 0;
			}
		}
		if (b->texture == op->texture) {
			if (box_holds(b->kills, all)) {
				return 2;
			}
			if (b->blend && !box_holds(drawn, b->box)) {
				return 0;
			}
			drawn = box_both(drawn, b->box);
		}
	}
	return 1;
}

static void
later_shrink(void)
{
	static struct { GLuint texture; int whole; } now[64];
	unsigned count = 0, textures = 0;

	for (unsigned i = 0; i < later.count; i++) {
		struct later_op *op = &later.ops[i];
		const struct later_box all = { 0, 0, op->width, op->height };
		unsigned n;

		whole_of[i] = -1;
		for (unsigned r = 0; r < 4; r++) {
			whole_read[i][r] = -1;
			for (n = 0; n < textures && !op->dead && op->read[r].texture != 0; n++) {
				if (now[n].texture == op->read[r].texture) {
					whole_read[i][r] = (int16_t)now[n].whole;
					break;
				}
			}
			if (n == textures && !op->dead && op->read[r].texture != 0) {
				op->read[r].twin = later_texture(op->read[r].texture)->held;    /* (from an earlier picture) */
			}
		}
		if (op->dead) {
			continue;
		}
		for (n = 0; n < textures && now[n].texture != op->texture; n++) {
		}
		if (n == textures) {
			if (textures == 64) {
				return;
			}
			now[textures++] = (typeof(now[0])){ op->texture, -1 };
			later_texture(op->texture)->part = (struct later_box){ 0, 0, 0, 0 };
			if (later_texture(op->texture)->held != 0) {
				if (box_holds(op->kills, all) || later_part_only(i) != 0) {
					later_let_go(op->texture);
				} else {
					later.giving = i;
					later_give_back(later.owner, op->texture);
				}
			}
		}
		if (box_holds(op->kills, all) && !op->itself) {
			if (now[n].whole >= 0) {
				wholes[now[n].whole].killed = true;
			}
			wholes[count] = (struct later_whole){ .texture = op->texture, .width = op->width, .height = op->height, .first = i,
				.able = later_texture(op->texture)->plain && later_texture(op->texture)->lent == 0 && (long)op->width * op->height >= LATER_LARGE };
			now[n].whole = (int)count++;
		} else if (now[n].whole >= 0 && wholes[now[n].whole].able) {
			int part = later_part_only(i);

			later_texture(op->texture)->part = (struct later_box){ 0, 0, 0, 0 };
			if (part != 0) {
				later_texture(op->texture)->part = box_both(op->kills, op->box);
				wholes[now[n].whole].killed = true;     /* (used for something else: the rest of it is nothing to anybody) */
				wholes[count] = (struct later_whole){ .texture = op->texture, .width = op->width, .height = op->height, .first = i };
				now[n].whole = (int)count++;
			}
		}
		if (!box_empty(later_texture(op->texture)->part)) {
			later_texture(op->texture)->part = box_holds(op->kills, all) ? (struct later_box){ 0, 0, 0, 0 } :
			    box_both(later_texture(op->texture)->part, op->box);
		}
		whole_of[i] = (int16_t)now[n].whole;
	}
	/* what is drawn into each: can it be drawn smaller, and is it all something small? */
	for (unsigned u = 0; u < count; u++) {
		bool any = false;

		wholes[u].smooth = true;
		for (unsigned i = wholes[u].first; wholes[u].able && i < later.count; i++) {
			if (whole_of[i] == (int)u && !later.ops[i].dead && !later.ops[i].clear) {
				wholes[u].drawn = box_both(wholes[u].drawn, later.ops[i].box);
			}
		}
		for (unsigned i = wholes[u].first; wholes[u].able && i < later.count; i++) {
			const struct later_op *op = &later.ops[i];

			if (whole_of[i] != (int)u || op->dead || op->clear) {
				continue;
			}
			if (op->itself || ((op->view[0] | op->view[1] | op->view[2] | op->view[3] | op->width | op->height) & 3) != 0) {
				if (op->itself || op->view[0] != 0 || op->view[1] != 0 || op->view[2] != op->width || op->view[3] != op->height) {
					wholes[u].able = false;
				}
			}
			/* (the edges of a shape are not smooth, nor are those of a thing that is smaller than the rest) */
			if (op->program->edges || !box_holds(op->box, wholes[u].drawn)) {
				wholes[u].smooth = false;
			}
			for (unsigned r = 0; r < 4; r++) {
				const struct later_box from = op->read[r].texture != 0 ? later_touched(&op->read[r]) : (struct later_box){ 0, 0, 0, 0 };

				if (op->read[r].texture == 0 || later_noise(&op->read[r])) {
					continue;
				}
				any = true;
				if (op->box.x1 - op->box.x0 < 6 * (from.x1 - from.x0) || op->box.y1 - op->box.y0 < 6 * (from.y1 - from.y0)) {
					wholes[u].smooth = false;
				}
			}
		}
		wholes[u].smooth &= any;
		if (later.only != 0 && wholes[u].able) {
			bool mask = false;

			for (unsigned i = wholes[u].first; i < later.count; i++) {
				mask |= whole_of[i] == (int)u && later.ops[i].read[1].texture != 0;
			}
			wholes[u].able = wholes[u].smooth && (later.only == 1 || (later.only == 2) == mask);
		}
	}
	/* from the readers to what they read; a chain of five settles in as many rounds at most */
	for (unsigned round = 0; round < 6; round++) {
		for (unsigned u = 0; u < count; u++) {
			wholes[u].read = false;
			wholes[u].by = -1;
			wholes[u].next = wholes[u].able ? 2 : 0;
		}
		for (unsigned i = later.count; i-- > 0;) {
			const struct later_op *op = &later.ops[i];

			for (unsigned r = 0; r < 4 && !op->dead; r++) {
				struct later_whole *u = whole_read[i][r] >= 0 ? &wholes[whole_read[i][r]] : NULL;
				unsigned own = whole_of[i] >= 0 ? wholes[whole_of[i]].shift : 0, most;
				struct later_box from;
				float x, y;

				if (u == NULL || !u->able) {
					continue;
				}
				u->read = true;
				u->smooth &= box_holds(u->drawn, op->read[r].box);
				if (u->smooth) {
					continue;
				}
				from = later_touched(&op->read[r]);
				x = (float)(op->box.x1 - op->box.x0) / (float)(from.x1 - from.x0);
				y = (float)(op->box.y1 - op->box.y0) / (float)(from.y1 - from.y0);
				x = x > y ? x : y;
				most = x > .9f && x < 1.1f ? own : x < .3f ? 2 + own : 0;
				u->by = most < u->next ? (int)i : u->by;
				u->next = most < u->next ? most : u->next;
			}
		}
		for (unsigned u = 0; u < count; u++) {
			wholes[u].shift = wholes[u].read ? wholes[u].next : 0;
		}
	}
	/* (the first of a chain, which reads something sharp: half its size, so that each step makes one pixel of four, none is missed) */
	for (unsigned i = 0; i < later.count; i++) {
		const struct later_op *op = &later.ops[i];
		struct later_whole *w = whole_of[i] >= 0 ? &wholes[whole_of[i]] : NULL;

		for (unsigned r = 0; r < 4 && w != NULL && w->shift == 2 && !w->smooth && !op->dead; r++) {
			const struct later_box from = op->read[r].texture != 0 ? later_touched(&op->read[r]) : (struct later_box){ 0, 0, 0, 0 };

			if (op->read[r].texture != 0 && !later_noise(&op->read[r]) && (whole_read[i][r] < 0 || wholes[whole_read[i][r]].shift == 0) &&
			    op->read[r].twin == 0 && op->box.x1 - op->box.x0 < 3 * (from.x1 - from.x0)) {
				w->shift = 1;
			}
		}
	}
	for (unsigned u = 0; u < count && pass_lines(); u++) {
		const struct later_whole *w = &wholes[u];

		if (w->width * w->height >= LATER_LARGE && !later_texture(w->texture)->image) {
			say("gl-later: large: %u (%dx%d) from %u on: %s%s%s%s, by %d at 1/%d\n", w->texture, w->width, w->height, w->first,
			    w->able ? "able" : "not able", w->smooth ? ", smooth" : "", w->killed ? ", written over" : "", w->read ? "" : ", not read", w->by, 1 << w->shift);
		}
	}
	for (unsigned i = 0; i < LATER_TWINS; i++) {
		later.twins[i].used = false;
	}
	for (unsigned i = 0; i < later.count; i++) {
		for (unsigned r = 0; r < 4; r++) {
			if (later.ops[i].read[r].twin != 0) {
				later.twins[later.ops[i].read[r].twin - 1].used = true;         /* (held since an earlier picture) */
			}
		}
	}
	for (unsigned u = 0; u < count; u++) {
		if (wholes[u].shift != 0 && (wholes[u].twin = (uint8_t)later_twin(wholes[u].width, wholes[u].height, wholes[u].shift)) == 0) {
			return;                 /* (more than there are twins: all of them as they are) */
		}
	}
	for (unsigned i = 0; i < later.count; i++) {
		struct later_op *op = &later.ops[i];

		if (op->dead) {
			continue;
		}
		if (whole_of[i] >= 0 && wholes[whole_of[i]].shift != 0) {
			op->twin = wholes[whole_of[i]].twin;
			if (!op->clear) {
				later.twins[op->twin - 1].drawn = box_both(later.twins[op->twin - 1].drawn, op->box);
			}
			if (i == wholes[whole_of[i]].first) {
				later.shrunk++;
				if (!wholes[whole_of[i]].killed) {
					later.twins[op->twin - 1].of = op->texture;
					later_texture(op->texture)->held = op->twin;
				}
			}
		}
		for (unsigned r = 0; r < 4; r++) {
			if (whole_read[i][r] >= 0 && wholes[whole_read[i][r]].shift != 0) {
				op->read[r].twin = wholes[whole_read[i][r]].twin;
			}
		}
	}
}

/*
 * Copies that needn't be made.
 *
 * CoreAnimation copies whole pictures from one texture to another, pixel for pixel: the wallpaper to where it is read once
 * more, twice for the wallpaper that comes, and once for every picture while it moves. Whoever reads the copy can as well
 * read what it was made from, if that is still as it was.
 *
 * If the copy is not written over in the same picture, it might still be read later on. It is not made then either: the
 * texture is noted as being on loan from the other (struct later_loan), and is read there. It is made after all, by a blit,
 * before the other changes, or before something is drawn into it that needs what is there. If CoreAnimation deletes the
 * other, that is put off until the loan is over.
 */
static void
later_delete_over(void)
{
	for (; later.over_count != 0; later.over_count--) {
		const GLuint name = later.over[later.over_count - 1];

		later_forget(name);
		glDeleteTextures(1, &name);
	}
}

static void
later_settled(unsigned n)
{
	struct later_loan *loan = &later.loans[n];
	struct later_texture *from = later_texture(loan->from);
	const GLuint name = loan->from;
	const bool gone = loan->gone;
	int box[4] = { loan->box.x0, loan->box.y0, loan->box.x1, loan->box.y1 };
	struct tight *t = tight_of(later.owner, loan->texture);

	/* (what is in the texture itself is older: the next clear is to count it as drawn) */
	if (t != NULL && t->known) {
		tight_grow(t, box);
	}
	later_texture(loan->texture)->loan = 0;
	memset(loan, 0, sizeof(*loan));
	from->lent--;
	if (gone && from->lent == 0) {
		later.over[later.over_count++] = name;
		if (!later.running) {
			later_delete_over();
		}
	}
}

/* The texture gets what it has on loan, and so do those that have theirs from it. */
static void
later_real(struct eagl *e, GLuint name)
{
	struct later_texture *t = later_texture(name);
	static GLuint into, out;

	if (t == NULL || (t->loan == 0 && t->lent == 0)) {
		return;
	}
	for (unsigned i = 0; i < LATER_LOANS; i++) {
		const struct later_loan *loan = &later.loans[i];
		const struct later_box b = loan->box;
		const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
		GLint read = 0, draw = 0;
		GLboolean mask[4];

		if (loan->texture == 0 || (loan->texture != name && loan->from != name)) {
			continue;
		}
		t = later_texture(loan->texture);
		glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
		glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
		if (into == 0) {
			glGenFramebuffers(1, &into);
			glGenFramebuffers(1, &out);
		}
		glBindFramebuffer(GL_READ_FRAMEBUFFER, out);
		glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, loan->from, 0);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, into);
		glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, loan->texture, 0);
		if (scissor) {
			glDisable(GL_SCISSOR_TEST);
		}
		if (!box_holds(b, (struct later_box){ 0, 0, t->width, t->height })) {
			glGetBooleanv(0x0c23 /* GL_COLOR_WRITEMASK */, mask);
			glColorMask(1, 1, 1, 1);
			glClearColor(0, 0, 0, 0);
			glClear(GL_COLOR_BUFFER_BIT);
			glClearColor(e->clear_colour[0], e->clear_colour[1], e->clear_colour[2], e->clear_colour[3]);
			glColorMask(mask[0], mask[1], mask[2], mask[3]);
		}
		glBlitFramebuffer(b.x0 + loan->x, b.y0 + loan->y, b.x1 + loan->x, b.y1 + loan->y, b.x0, b.y0, b.x1, b.y1, GL_COLOR_BUFFER_BIT,
		    0x2600 /* GL_NEAREST */);
		glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
		glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
		if (scissor) {
			glEnable(GL_SCISSOR_TEST);
		}
		glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw);
		later.given_back++;
		if (pass_lines()) {
			say("gl-later: %u (%dx%d) gets its copy of %u after all; op %u of %u; %s\n", loan->texture, t->width, t->height, loan->from,
			    later.giving, later.count, eagl_slot_name(e->last_slot * 8));
		}
		later_settled(i);
	}
}

/* A read of a copy (its pixels in box) becomes one of what it was copied from, x and y away. False: it cannot. */
static bool
later_reads_first(struct later_op *op, unsigned k, GLuint name, int x, int y, struct later_box box)
{
	const struct later_texture *t = later_texture(op->read[k].texture), *first = later_texture(name);
	const struct later_program *p = op->program;
	const float w = (float)t->width / (float)first->width, h = (float)t->height / (float)first->height;
	const float dx = (float)x / (float)first->width, dy = (float)y / (float)first->height;
	const bool inside = box_holds(box, op->read[k].box);
	const int8_t at = p->reads[k] == READS_BEHIND ? p->texmat_behind : p->texmat[p->reads[k] == READS_CORNER1];
	struct later_box b = op->read[k].box;

	/* (past its edges it reads the edge's pixels: that can be had where the program holds the place within a box) */
	if (!p->movable[k] || name == op->texture || first->image || first->held != 0 || (op->read[k].code & 0xf0) != 0x50 ||
	    (!inside && !(p->clamped[k] && box_holds(box, (struct later_box){ 0, 0, t->width, t->height })))) {
		return false;
	}
	for (unsigned i = 0; i < op->value_count; i++) {
		float *v = later.values + op->values[i].at;

		if (op->values[i].location == at) {
			v[0] *= w;
			v[1] *= h;
			v[2] = v[2] * w + dx;
			v[3] = v[3] * h + dy;
		} else if (p->clamped[k] && op->values[i].location == p->clamp) {
			const float low[2] = { ((float)(box.x0 + x) + .5f) / (float)first->width, ((float)(box.y0 + y) + .5f) / (float)first->height };
			const float high[2] = { ((float)(box.x1 + x) - .5f) / (float)first->width, ((float)(box.y1 + y) - .5f) / (float)first->height };

			for (unsigned n = 0; n < 4; n++) {
				v[n] = n % 2 == 0 ? v[n] * w + dx : v[n] * h + dy;
				if (!inside) {
					v[n] = v[n] < low[n % 2] ? low[n % 2] : v[n] > high[n % 2] ? high[n % 2] : v[n];
				}
			}
		} else if (p->reads[k] == READS_BLUR && op->values[i].location == p->offset) {
			for (unsigned n = 0; n < op->values[i].count; n++) {
				v[2 * n] *= w;
				v[2 * n + 1] *= h;
			}
		}
	}
	b = inside ? b : box_common(b, box);
	op->read[k].box = (struct later_box){ b.x0 + x, b.y0 + y, b.x1 + x, b.y1 + y };
	later_texture(op->read[k].texture)->waiting--;
	later_texture(name)->waiting++;
	op->read[k].texture = name;
	if (op->copied && k == 0) {
		op->copied_x += x;
		op->copied_y += y;
	}
	later.folded++;
	return true;
}

static void
later_fold(struct eagl *e)
{
	for (unsigned r = 0; r < later.count; r++) {
		struct later_op *op = &later.ops[r];
		struct later_texture *t = later_texture(op->texture);

		if (op->dead) {
			continue;
		}
		for (unsigned k = 0; k < 4; k++) {
			const GLuint name = op->read[k].texture;
			struct later_op *copy = NULL;
			struct later_box touched;
			unsigned c;
			bool good;

			if (name == 0 || name == op->texture || later_texture(name)->image) {
				continue;
			}
			touched = later_touched(&op->read[k]);
			for (c = r; c-- > 0 && copy == NULL;) {
				if (!later.ops[c].dead && later.ops[c].texture == name && box_meets(box_both(later.ops[c].box, later.ops[c].kills), touched)) {
					copy = &later.ops[c];
					break;
				}
			}
			if (copy == NULL) {
				if (later_texture(name)->loan != 0) {
					const struct later_loan loan = later.loans[later_texture(name)->loan - 1];

					if (!later_reads_first(op, k, loan.from, loan.x, loan.y, loan.box)) {
						later.giving = r;
						later_real(e, name);
					}
				}
				continue;
			}
			good = copy->copied;
			if (good && copy->blend) {
				/* (over nothing: a clear, and nothing since) */
				good = false;
				for (unsigned i = c; i-- > 0;) {
					const struct later_op *b = &later.ops[i];

					if (!b->dead && b->texture == name && box_meets(box_both(b->box, b->kills), copy->box)) {
						good = b->clear && b->colour[0] == 0 && b->colour[1] == 0 && b->colour[2] == 0 && b->colour[3] == 0 &&
						    box_holds(b->kills, copy->box);
						break;
					}
				}
			}
			for (unsigned i = c + 1; good && i < r; i++) {
				good = later.ops[i].dead || later.ops[i].texture != copy->read[0].texture;
			}
			if (good && later_reads_first(op, k, copy->read[0].texture, copy->copied_x, copy->copied_y, copy->rect[0])) {
				copy->folded = true;
			}
		}
		if (t->loan != 0) {
			if (box_holds(op->kills, (struct later_box){ 0, 0, op->width, op->height }) || later_part_only(r) != 0) {
				if (op->clear) {
					op->box = op->rect[0] = box_both(op->box, later.loans[t->loan - 1].box);
				}
				later_settled(t->loan - 1);
			} else {
				later.giving = r;
				later_real(e, op->texture);
			}
		}
		if (t->lent != 0) {
			later.giving = r;
			later_real(e, op->texture);
		}
	}
	/* and the copies that nobody reads now */
	for (unsigned c = 0; c < later.count; c++) {
		struct later_op *op = &later.ops[c], *clear = NULL;
		struct later_texture *t = later_texture(op->texture);
		struct later_box all = { 0, 0, op->width, op->height };
		bool wanted = false, over = false, changed = false;
		unsigned n;

		if (op->dead || !op->folded) {
			continue;
		}
		for (unsigned i = c + 1; i < later.count && !wanted && !over; i++) {
			const struct later_op *b = &later.ops[i];

			for (unsigned k = 0; k < 4 && !b->dead; k++) {
				wanted |= b->read[k].texture == op->texture && box_meets(op->box, later_touched(&b->read[k]));
			}
			if (!b->dead && !wanted && b->texture == op->texture) {
				over = box_holds(b->kills, all) || later_part_only(i) != 0;
				wanted = !over;
			}
		}
		for (unsigned i = c; i-- > 0 && clear == NULL;) {
			struct later_op *b = &later.ops[i];

			if (!b->dead && b->texture == op->texture) {
				if (!b->clear || !box_holds(b->kills, all)) {
					break;
				}
				clear = b;
			}
		}
		if (wanted || (clear == NULL && !box_holds(op->rect[0], all))) {
			continue;
		}
		if (!over) {
			for (unsigned i = c + 1; i < later.count && !changed; i++) {
				changed = !later.ops[i].dead && later.ops[i].texture == op->read[0].texture;
			}
			for (n = 0; n < LATER_LOANS && later.loans[n].texture != 0; n++) {
			}
			if (changed || n == LATER_LOANS || t->loan != 0) {
				continue;
			}
			later.loans[n] = (struct later_loan){ op->texture, op->read[0].texture, op->copied_x, op->copied_y, op->rect[0], false };
			t->loan = (uint8_t)(n + 1);
			later_texture(op->read[0].texture)->lent++;
		}
		op->dead = true;
		if (clear != NULL) {
			clear->dead = true;
			over = false;
			for (unsigned i = c + 1; i < later.count && !over; i++) {
				struct later_op *b = &later.ops[i];

				/* (the next clear counts what was drawn since this one, not what this one was to clear) */
				over = !b->dead && b->clear && b->texture == op->texture && box_holds(b->kills, all);
				if (over) {
					b->box = b->rect[0] = box_both(b->box, clear->box);
				}
			}
			if (!over) {
				struct tight *known = tight_of(e, op->texture);
				int box[4] = { clear->box.x0, clear->box.y0, clear->box.x1, clear->box.y1 };

				if (known != NULL && known->known) {
					tight_grow(known, box);
				}
			}
		}
	}
}

/*
 * The uses of a texture: one begins where a draw or a clear writes over a box, and is the draws within that box and the
 * reads of it until the next begins. If its box is written over later on without having been read by anybody else, it
 * needn't be in that texture at all.
 */
static struct later_use { unsigned first; struct later_box kills, box, cleared; bool stays; GLuint texture; bool read; } uses[LATER_OPS];

/* This box of a texture is wanted there, as the uses so far have left it: the last of them, and those that it doesn't hide. */
static void
later_stays(unsigned count, GLuint texture, struct later_box box)
{
	for (unsigned u = count; u-- > 0;) {
		if (uses[u].texture == texture && box_meets(uses[u].kills, box)) {
			uses[u].stays = true;
			if (box_holds(uses[u].kills, box)) {
				break;
			}
		}
	}
}

static void
later_move(void)
{
	static int16_t drawn_in[LATER_OPS], read_in[LATER_OPS][4];
	static struct { GLuint texture; int use; struct later_box cleared; } now[64];        /* cleared: all that clears so far were of */
	unsigned count = 0, textures = 0;

	for (unsigned i = 0; i < later.count; i++) {
		struct later_op *op = &later.ops[i];
		unsigned n;

		drawn_in[i] = -1;
		for (unsigned r = 0; r < 4 && !op->dead; r++) {
			struct later_box touched;

			read_in[i][r] = -1;
			if (op->read[r].texture == 0 || op->read[r].twin != 0) {
				continue;
			}
			touched = later_touched(&op->read[r]);
			for (n = 0; n < textures && now[n].texture != op->read[r].texture; n++) {
			}
			if (n == textures) {
				continue;
			}
			if (now[n].use >= 0) {
				uses[now[n].use].read = true;
			}
			if (now[n].use >= 0 && op->read[r].texture != op->texture && box_holds(uses[now[n].use].kills, op->read[r].box) && op->program->movable[r] &&
			    !uses[now[n].use].stays) {
				read_in[i][r] = (int16_t)now[n].use;
				uses[now[n].use].box = box_both(uses[now[n].use].box, op->read[r].box);
			} else {
				/* (it reads what several of them have left, or a place that cannot be moved) */
				if (now[n].use >= 0 && pass_lines()) {
					const struct later_box *k = &uses[now[n].use].kills, *b = &op->read[r].box;

					say("gl-later: %u: program %u reads %u at %d,%d+%dx%d, of %d,%d+%dx%d written (%s)\n", i, op->program->name,
					    op->read[r].texture, b->x0, b->y0, b->x1 - b->x0, b->y1 - b->y0, k->x0, k->y0, k->x1 - k->x0, k->y1 - k->y0,
					    op->itself ? "it reads itself" : !op->program->movable[r] ? "cannot be moved" : "past it");
				}
				later_stays(count, op->read[r].texture, touched);
			}
		}
		for (n = 0; n < textures && now[n].texture != op->texture; n++) {
		}
		if (n == textures) {
			if (textures == 64) {
				return;
			}
			now[n].texture = op->texture;
			now[n].use = -1;
			now[n].cleared = (struct later_box){ 0, 0, 0, 0 };
			textures++;
		}
		if (op->clear) {
			now[n].cleared = box_both(now[n].cleared, op->box);
		}
		if (op->dead) {
			continue;
		}
		if (now[n].use >= 0 && !op->clear && !op->blend && !op->itself && op->rects != 0 && !box_holds(uses[now[n].use].kills, op->box)) {
			/* (a frame of nothing around what was cleared: all of that is written then) */
			struct later_box written[LATER_RECTS + 1], wide = box_both(uses[now[n].use].kills, op->box);

			written[0] = uses[now[n].use].kills;
			memcpy(written + 1, op->rect, op->rects * sizeof(op->rect[0]));
			if (boxes_cover(written, op->rects + 1, wide)) {
				uses[now[n].use].kills = wide;
			}
		}
		if (!box_empty(op->kills) && !op->itself && later_texture(op->texture)->plain && box_holds(op->kills, op->box) &&
		    /* (not the first of what is drawn into a texture that has just been cleared, nor the next, until somebody reads it) */
		    !(!op->clear && now[n].use >= 0 && !uses[now[n].use].read && box_holds(uses[now[n].use].kills, op->box))) {
			struct later_box cleared = { 0, 0, 0, 0 };

			if (op->clear) {
				/* (what the use before drew counts as cleared by this one: tight_clear() counts from clear to clear) */
				cleared = now[n].cleared;
				if (now[n].use >= 0) {
					cleared = box_both(cleared, box_both(uses[now[n].use].box, uses[now[n].use].cleared));
				}
			}
			uses[count] = (struct later_use){ i, op->kills, op->clear ? (struct later_box){ 0, 0, 0, 0 } : op->box, cleared,
				op->twin != 0, op->texture, false };
			drawn_in[i] = (int16_t)count;
			now[n].use = (int)count++;
		} else if (now[n].use >= 0 && box_holds(uses[now[n].use].kills, op->box)) {
			drawn_in[i] = (int16_t)now[n].use;
			uses[now[n].use].stays |= op->twin != 0;
			uses[now[n].use].box = box_both(uses[now[n].use].box, op->box);
		} else {
			/* it draws past the box of the use before: what is there stays */
			later_stays(count, op->texture, op->box);
			now[n].use = -1;
		}
	}
	/* a use may go if all it wrote is written over by one that begins later */
	for (unsigned u = 0; u < count; u++) {
		bool gone = false;
		int slot = -1;
		unsigned others = 0;

		for (unsigned v = u + 1; v < count && !gone; v++) {
			gone = uses[v].texture == uses[u].texture && box_holds(uses[v].kills, box_both(uses[u].box, uses[u].cleared));
		}
		for (unsigned v = 0; v < count; v++) {
			others += uses[v].texture == uses[u].texture;
		}
		if (!gone || uses[u].stays || others < 2 || box_empty(uses[u].box) ||
		    (slot = later_slot(uses[u].texture, later.ops[uses[u].first].width, later.ops[uses[u].first].height, uses[u].box, 0)) < 0) {
			continue;
		}
		for (unsigned i = uses[u].first; i < later.count; i++) {
			struct later_op *op = &later.ops[i];

			if (op->dead) {
				continue;
			}
			if (drawn_in[i] == (int)u) {
				op->slot = slot;
				if (op->clear) {
					op->owed = op->box;
					op->box = op->rect[0] = uses[u].box;
				}
			}
			for (unsigned r = 0; r < 4; r++) {
				if (op->read[r].texture != 0 && read_in[i][r] == (int)u) {
					op->read[r].slot = slot;
				}
			}
		}
		later.moved++;
	}
}

/*
 * CoreAnimation reads the picture that is shown while it draws it: for the blur behind the row of applications, for what
 * is behind rounded corners. For each such read the GPU has to store the picture so far and load it again, all of it or
 * most, and it takes little of it.
 *
 * So what is read is drawn once more, that alone, into a small place of its own: of the draws so far, those that touch it. And
 * the picture itself is drawn at one go.
 */
static struct later_again { uint16_t op; int16_t slot; } agains[LATER_AGAIN];
static struct later_part { uint16_t op, part; int16_t slot; bool whole; } again_parts[LATER_AGAIN];

/* The first of the draws into a texture before op number `before` that this box of it is made of (-1: it was there before). */
static int
later_made_from(GLuint texture, unsigned before, struct later_box box)
{
	int from = -1, first = -1;

	for (unsigned i = before; i-- > 0;) {
		const struct later_op *op = &later.ops[i];

		if (op->dead || op->texture != texture || op->slot >= 0) {
			continue;
		}
		if (op->itself) {
			return -1;
		}
		if (from < 0 && box_holds(op->kills, box)) {
			from = (int)i;
		}
		first = (int)i;
	}
	if (from < 0 && first >= 0 && !later.ops[first].blend && box_holds(later.ops[first].box, box)) {
		from = first;           /* (see later_pass(): a black edge around a wallpaper, then the wallpaper) */
	}
	return from;
}

static void
later_again(void)
{
	static struct later_op made[LATER_OPS];
	static int state[LATER_OPS];            /* of a slot: the first op that it doesn't have yet */
	unsigned again = 0, parts = 0, count = 0, floats = 0;
	const unsigned first_slot = later.slot_count;

	for (unsigned r = 1; r < later.count; r++) {
		const struct later_op *op = &later.ops[r];
		const struct later_texture *t = later_texture(op->read[0].texture);
		const unsigned was_again = again, was_parts = parts, was_slots = later.slot_count;
		unsigned pieces = op->part_count > 1 ? op->part_count : 1, shift = 0;
		struct later_atlas was[LATER_ATLASES];
		int was_state[16];
		int16_t was_slot[16];
		bool good = true, drawn = false;

		if (op->dead || op->clear || op->itself || op->read[0].texture == 0 || !t->image || op->read[0].slot >= 0 || !op->program->movable[0]) {
			continue;
		}
		for (unsigned i = 0; i < r && !drawn; i++) {
			drawn = !later.ops[i].dead && later.ops[i].texture == op->read[0].texture;
		}
		if (!drawn) {
			continue;
		}
		memcpy(was, later.atlases, sizeof(was));
		if ((op->read[0].code & 7) != 1 && (op->read[0].box.x1 - op->read[0].box.x0) > 4 * (op->box.x1 - op->box.x0) &&
		    (op->read[0].box.y1 - op->read[0].box.y0) > 4 * (op->box.y1 - op->box.y0) && ((t->width | t->height) & 1) == 0) {
			shift = 1;              /* (made much smaller: half of it is good enough, and all its pieces fit one place) */
			pieces = 1;
		}
		for (unsigned k = 0; k < pieces && good; k++) {
			struct later_box box = pieces > 1 ? later.parts[op->part + k] : op->read[0].box;
			int slot = -1, from = -1;

			if (shift != 0) {
				box = (struct later_box){ (box.x0 - 2) & ~1, (box.y0 - 2) & ~1, (box.x1 + 3) & ~1, (box.y1 + 3) & ~1 };
			}
			good = !box_empty(box) && box_holds((struct later_box){ 0, 0, t->width, t->height }, box) && k < 16;
			if (!good) {
				break;
			}
			/* a place that has it already, or as it was a little earlier */
			for (unsigned i = first_slot; i < later.slot_count && slot < 0; i++) {
				if (later.slots[i].of == op->read[0].texture && later.slots[i].shift == shift && box_holds(later.slots[i].box, box)) {
					slot = (int)i;
					from = state[i];
				}
			}
			if (slot < 0) {
				from = later_made_from(op->read[0].texture, r, box);
				good = from >= 0 && (slot = later_slot(op->read[0].texture, t->width, t->height, box, shift)) >= 0;
				if (!good) {
					break;
				}
				later.slots[slot].of = op->read[0].texture;
			}
			was_state[k] = state[slot];
			was_slot[k] = (int16_t)slot;
			for (unsigned i = (unsigned)from; i < r && good; i++) {
				const struct later_op *b = &later.ops[i];

				if (b->dead || b->texture != op->read[0].texture || b->slot >= 0 || !box_meets(b->box, later.slots[slot].box)) {
					continue;
				}
				good = again < LATER_AGAIN && !b->itself;
				if (good) {
					agains[again++] = (struct later_again){ (uint16_t)i, (int16_t)slot };
				}
			}
			state[slot] = (int)r;
			good &= parts < LATER_AGAIN;
			if (good) {
				again_parts[parts++] = (struct later_part){ (uint16_t)r, (uint16_t)k, (int16_t)slot, pieces == 1 };
				drawn = true;
			} else {
				state[slot] = was_state[k];
				break;
			}
		}
		if (!good) {
			if (pass_lines()) {
				const struct later_box b = op->read[0].box;

				say("gl-later: %u: reads the picture that is shown at %d,%d+%dx%d, in %u pieces: not drawn again\n", r, b.x0, b.y0,
				    b.x1 - b.x0, b.y1 - b.y0, pieces);
				for (unsigned k = 0; k < op->part_count; k++) {
					const struct later_box q = later.parts[op->part + k];

					say("gl-later:   piece %d,%d+%dx%d\n", q.x0, q.y0, q.x1 - q.x0, q.y1 - q.y0);
				}
			}
			for (unsigned k = parts - was_parts; k-- > 0;) {
				state[was_slot[k]] = was_state[k];
			}
			memcpy(later.atlases, was, sizeof(was));
			later.slot_count = was_slots;
			again = was_again;
			parts = was_parts;
		}
	}
	for (unsigned i = 0; i < parts; i++) {
		if (again_parts[i].part != 0) {
			floats += LATER_UNIFORMS * LATER_FLOATS;
		}
	}
	if (parts == 0 || later.count + again + parts > LATER_OPS || later.value_used + floats > LATER_VALUES) {
		later.slot_count = first_slot;
		return;
	}
	for (unsigned i = 0, p = 0; i < later.count; i++) {
		const struct later_op *op = &later.ops[i];

		if (p == parts || again_parts[p].op != i) {
			made[count++] = *op;
		} else {
			const bool one = again_parts[p].whole;

			for (; p < parts && again_parts[p].op == i; p++) {
				const unsigned k = again_parts[p].part;
				struct later_op *to = &made[count++];

				*to = *op;
				to->read[0].slot = again_parts[p].slot;
				if (one) {
					continue;
				}
				/* each of its rectangles reads another place: a draw and uniforms for each */
				to->read[0].box = later.parts[op->part + k];
				to->indices += 6 * k;
				to->count = 6;
				if (op->rects != 0) {
					to->rects = 1;
					to->rect[0] = to->box = op->rect[k];
					to->kills = op->blend ? (struct later_box){ 0, 0, 0, 0 } : op->rect[k];
				} else {
					to->kills = (struct later_box){ 0, 0, 0, 0 };
				}
				for (unsigned v = 0; k != 0 && v < to->value_count; v++) {
					unsigned size = to->values[v].count * (unsigned)value_floats[to->values[v].kind];

					memcpy(later.values + later.value_used, later.values + to->values[v].at, size * sizeof(float));
					to->values[v].at = later.value_used;
					later.value_used += size;
				}
			}
		}
		for (unsigned k = 0; k < again; k++) {
			if (agains[k].op == i) {
				struct later_op *to = &made[count++];

				*to = *op;
				to->slot = agains[k].slot;
				to->again = true;
				to->box = box_common(op->box, later.slots[to->slot].box);
				to->kills = box_common(op->kills, later.slots[to->slot].box);
				for (unsigned q = 0; q < to->rects; q++) {
					to->rect[q] = box_common(op->rect[q], later.slots[to->slot].box);
				}
			}
		}
	}
	memcpy(later.ops, made, count * sizeof(made[0]));
	later.count = count;
	later.again += again;
}

/* ---- and they are drawn ------------------------------------------------------------------------------ */

static struct {
	GLuint framebuffer, program, bound[4];
	int view[4], box[4];
	bool blend, scissor;
	GLenum source, destination;
	unsigned unit;
	int layout;
} later_gl;

static void
later_target_made(GLuint *texture, GLuint *framebuffer, int width, int height)
{
	glGenTextures(1, texture);
	glActiveTexture(GL_TEXTURE0 + later_gl.unit);
	glBindTexture(GL_TEXTURE_2D, *texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	later_gl.bound[later_gl.unit] = *texture;
	glGenFramebuffers(1, framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, *framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *texture, 0);
	later_gl.framebuffer = *framebuffer;
	later_size(*texture, width, height, false, false);
}

/* The framebuffer an op draws into. */
static GLuint
later_framebuffer(const struct later_op *op)
{
	if (op->slot >= 0) {
		return later.atlases[later.slots[op->slot].atlas].framebuffer;
	}
	if (op->twin != 0) {
		return later.twins[op->twin - 1].framebuffer;
	}
	return op->framebuffer;
}

static bool
later_atlas_made(struct later_atlas *a, struct eagl *e)
{
	if (a->texture != 0) {
		return true;
	}
	later_target_made(&a->texture, &a->framebuffer, LATER_ATLAS, LATER_ATLAS);
	(void)e;
	return true;
}

static void
later_scissor(bool on, struct later_box b)
{
	int box[4] = { b.x0, b.y0, b.x1 > b.x0 ? b.x1 - b.x0 : 0, b.y1 > b.y0 ? b.y1 - b.y0 : 0 };

	if (later_gl.scissor != on) {
		(on ? glEnable : glDisable)(GL_SCISSOR_TEST);
		later_gl.scissor = on;
	}
	if (on && memcmp(box, later_gl.box, sizeof(box)) != 0) {
		glScissor(box[0], box[1], box[2], box[3]);
		memcpy(later_gl.box, box, sizeof(box));
	}
}

/* The box an op writes, where it does. */
static struct later_box
later_place(const struct later_op *op)
{
	struct later_box b = op->box;

	if (op->slot >= 0) {
		const struct later_slot *to = &later.slots[op->slot];
		const int more = (1 << to->shift) - 1, dx = to->x - (to->box.x0 >> to->shift), dy = to->y - (to->box.y0 >> to->shift);

		return (struct later_box){ (b.x0 >> to->shift) + dx, (b.y0 >> to->shift) + dy, ((b.x1 + more) >> to->shift) + dx,
			((b.y1 + more) >> to->shift) + dy };
	}
	if (op->twin != 0) {
		const struct later_twin *t = &later.twins[op->twin - 1];
		int more = (1 << t->shift) - 1;

		return op->clear ? (struct later_box){ 0, 0, t->width, t->height } :
		    (struct later_box){ b.x0 >> t->shift, b.y0 >> t->shift, (b.x1 + more) >> t->shift, (b.y1 + more) >> t->shift };
	}
	return b;
}

static void
later_make(struct eagl *e, struct later_op *op)
{
	const struct later_slot *to = op->slot >= 0 ? &later.slots[op->slot] : NULL;
	const unsigned smaller = to != NULL ? to->shift : 0;
	const int dx = to != NULL ? to->x - (to->box.x0 >> smaller) : 0, dy = to != NULL ? to->y - (to->box.y0 >> smaller) : 0;
	const struct later_twin *twin = op->twin != 0 ? &later.twins[op->twin - 1] : NULL;
	const struct later_box box = later_place(op);
	int view[4] = { (op->view[0] >> smaller) + dx, (op->view[1] >> smaller) + dy, op->view[2] >> smaller, op->view[3] >> smaller };

	if (box_empty(box)) {
		return;
	}
	if (twin != NULL) {
		if (view[0] == 0 && view[1] == 0 && view[2] == op->width && view[3] == op->height) {
			view[2] = twin->width;
			view[3] = twin->height;
		} else {
			for (unsigned i = 0; i < 4; i++) {
				view[i] >>= twin->shift;
			}
		}
	}
	later_scissor(true, box);
	if (op->clear) {
		glClearColor(op->colour[0], op->colour[1], op->colour[2], op->colour[3]);
		glClear(GL_COLOR_BUFFER_BIT);
		later.drawn++;
		return;
	}
	if (memcmp(view, later_gl.view, sizeof(view)) != 0) {
		glViewport(view[0], view[1], view[2], view[3]);
		memcpy(later_gl.view, view, sizeof(view));
	}
	if (op->round == ROUND_MASK) {
		if (later_gl.blend) {
			glDisable(GL_BLEND);
			later_gl.blend = false;
		}
		glColorMask(0, 0, 0, 1);
		glClearColor(0, 0, 0, 1);
		glClear(GL_COLOR_BUFFER_BIT);           /* (the thing's whole box: what is not a corner is inside) */
	} else if (op->blend != later_gl.blend) {
		(op->blend ? glEnable : glDisable)(GL_BLEND);
		later_gl.blend = op->blend;
	}
	if (op->round == ROUND_FILL) {
		glBlendFuncSeparate(0x304 /* GL_DST_ALPHA */, 0x305 /* GL_ONE_MINUS_DST_ALPHA */, 1, 0);
		later_gl.source = later_gl.destination = ~0u;
	} else if (op->round == ROUND_NOT && op->blend && (op->source != later_gl.source || op->destination != later_gl.destination)) {
		glBlendFunc(op->source, op->destination);
		later_gl.source = op->source;
		later_gl.destination = op->destination;
	}
	for (unsigned unit = 0; unit < 4; unit++) {
		const struct later_read *r = &op->read[unit];
		const struct later_slot *s = r->slot >= 0 ? &later.slots[r->slot] : NULL;
		GLuint name = s != NULL ? later.atlases[s->atlas].texture : r->twin != 0 ? later.twins[r->twin - 1].texture : r->texture;
		uint8_t code = r->twin != 0 ? (uint8_t)((r->code & 0xf0) | 2) : r->code;        /* (a twin between its pixels) */
		struct later_texture *t;

		if (name == 0) {
			continue;
		}
		t = later_texture(name);
		if (later_gl.bound[unit] != name || t->applied != code) {
			if (later_gl.unit != unit) {
				glActiveTexture(GL_TEXTURE0 + unit);
				later_gl.unit = unit;
			}
			if (later_gl.bound[unit] != name) {
				glBindTexture(GL_TEXTURE_2D, name);
				later_gl.bound[unit] = name;
			}
			later_apply_parameters(t, code);
		}
	}
	if (later_gl.program != op->program->name) {
		glUseProgram(op->program->name);
		later_gl.program = op->program->name;
	}
	for (unsigned i = 0; i < op->value_count; i++) {
		later_apply_uniform(op->program, op->values[i].location, op->values[i].kind, op->values[i].count, later.values + op->values[i].at);
	}
	if (later_gl.layout != (int)op->layout) {
		const struct later_layout *l = &later.layouts[op->layout];

		for (GLuint i = 0; i < 8; i++) {
			if (l->a[i].on) {
				glVertexAttribPointer(i, l->a[i].size, l->a[i].type, l->a[i].normalized, (GLsizei)l->stride, later.vertices + l->a[i].offset);
			}
			if (l->a[i].on && !later.arrays[i].on) {
				glEnableVertexAttribArray(i);
			} else if (!l->a[i].on && later.arrays[i].on) {
				glDisableVertexAttribArray(i);
			}
			later.arrays[i].on = l->a[i].on;        /* (put back by later_run()) */
		}
		later_gl.layout = (int)op->layout;
	}
	glDrawElements(op->mode, (GLsizei)op->count, GL_UNSIGNED_SHORT, later.indices + op->indices);
	if (op->round == ROUND_MASK) {
		glColorMask(1, 1, 1, 1);
	}
	if (twin != NULL) {
		/*
		 * It is read between its pixels: a picture that takes only a part of the texture gets a row and a column more, the
		 * same as its last, or its edge would fade into what is not drawn.
		 */
		const struct later_box d = twin->drawn;
		const int half = 1 << (twin->shift - 1), more = half - 1;
		const int x0 = (d.x0 + more) >> twin->shift, y0 = (d.y0 + more) >> twin->shift;
		const int x1 = (d.x1 + more) >> twin->shift, y1 = (d.y1 + more) >> twin->shift;

		for (int k = 0; k < 9; k++) {
			const int dx = k % 3 - 1, dy = k / 3 - 1;

			if (k == 4 || (dx < 0 && (x0 == 0 || op->box.x0 != d.x0)) || (dx > 0 && (x1 >= twin->width || op->box.x1 != d.x1)) ||
			    (dy < 0 && (y0 == 0 || op->box.y0 != d.y0)) || (dy > 0 && (y1 >= twin->height || op->box.y1 != d.y1))) {
				continue;
			}
			later_scissor(true, (struct later_box){ dx < 0 ? x0 - 1 : dx > 0 ? x1 : box.x0, dy < 0 ? y0 - 1 : dy > 0 ? y1 : box.y0,
			    dx < 0 ? x0 : dx > 0 ? x1 + 1 : box.x1, dy < 0 ? y0 : dy > 0 ? y1 + 1 : box.y1 });
			glViewport(view[0] + dx, view[1] + dy, view[2], view[3]);
			glDrawElements(op->mode, (GLsizei)op->count, GL_UNSIGNED_SHORT, later.indices + op->indices);
			later_gl.view[2] = -1;
		}
	}
	later.drawn++;
	(void)e;
}

/* A read that goes to another place now: the uniforms that say where. */
static void
later_redirect(struct later_op *op)
{
	for (unsigned unit = 0; unit < 4; unit++) {
		const struct later_slot *s;
		const struct later_program *p = op->program;
		int8_t at;

		if (op->clear || op->again || op->read[unit].texture == 0 || op->read[unit].slot < 0) {
			continue;
		}
		s = &later.slots[op->read[unit].slot];
		at = p->reads[unit] == READS_BEHIND ? p->texmat_behind : p->texmat[p->reads[unit] == READS_CORNER1];
		for (unsigned i = 0; i < op->value_count; i++) {
			float *v = later.values + op->values[i].at;
			const float w = (float)(s->width >> s->shift) / LATER_ATLAS, h = (float)(s->height >> s->shift) / LATER_ATLAS;
			const float x = (float)(s->x - (s->box.x0 >> s->shift)) / LATER_ATLAS, y = (float)(s->y - (s->box.y0 >> s->shift)) / LATER_ATLAS;

			if (op->values[i].location == at) {
				v[0] *= w;
				v[1] *= h;
				v[2] = v[2] * w + x;
				v[3] = v[3] * h + y;
			} else if (p->clamped[unit] && op->values[i].location == p->clamp) {
				for (unsigned k = 0; k < 4; k += 2) {
					v[k] = v[k] * w + x;
					v[k + 1] = v[k + 1] * h + y;
				}
			} else if (p->reads[unit] == READS_BLUR && op->values[i].location == p->offset) {
				for (unsigned k = 0; k < op->values[i].count; k++) {
					v[2 * k] *= w;
					v[2 * k + 1] *= h;
				}
			}
		}
	}
}

/* Where an op draws, as one number: a texture's name, or an atlas. */
static inline int
later_where(const struct later_op *op)
{
	return op->slot >= 0 ? -1 - later.slots[op->slot].atlas : op->twin != 0 ? -100 - op->twin : (int)op->texture;
}

/* Must the later of two ops stay after the other? */
static bool
later_after(const struct later_op *a, const struct later_op *b)
{
	if (a->texture == b->texture && a->slot == b->slot && a->twin == b->twin && box_meets(a->box, b->box)) {
		return true;
	}
	for (unsigned r = 0; r < 4; r++) {
		if (b->read[r].texture == a->texture && b->read[r].texture != 0 && b->read[r].slot == a->slot && b->read[r].twin == a->twin &&
		    box_meets(a->box, later_touched(&b->read[r]))) {
			return true;
		}
		if (a->read[r].texture == b->texture && a->read[r].texture != 0 && a->read[r].slot == b->slot && a->read[r].twin == b->twin &&
		    box_meets(b->box, later_touched(&a->read[r]))) {
			return true;
		}
	}
	return false;
}

/* A pass: these ops, all into the same. */
static void
later_pass(struct eagl *e, const uint16_t *list, unsigned count, bool shown)
{
	struct later_op *first = &later.ops[list[0]];
	struct later_box all = { 0, 0, 0, 0 }, tiles, written[24];
	unsigned writes = 0;
	int width = first->slot >= 0 ? LATER_ATLAS : first->width, height = first->slot >= 0 ? LATER_ATLAS : first->height;
	GLuint framebuffer;
	bool covered = false, empty = false;
	GLenum error;

	if (first->slot >= 0) {
		struct later_atlas *a = &later.atlases[later.slots[first->slot].atlas];

		later_atlas_made(a, e);
	} else if (first->twin != 0) {
		struct later_twin *t = &later.twins[first->twin - 1];

		if (t->texture == 0) {
			later_target_made(&t->texture, &t->framebuffer, t->width, t->height);
		}
		width = t->width;
		height = t->height;
	}
	framebuffer = later_framebuffer(first);
	for (unsigned i = 0; i < count; i++) {
		all = box_both(all, later_place(&later.ops[list[i]]));
	}
	if (box_empty(all)) {
		return;
	}
	tiles = (struct later_box){ all.x0 & -LATER_TILE, all.y0 & -LATER_TILE, (all.x1 + LATER_TILE - 1) & -LATER_TILE,
		(all.y1 + LATER_TILE - 1) & -LATER_TILE };
	tiles.x1 = tiles.x1 > width ? width : tiles.x1;
	tiles.y1 = tiles.y1 > height ? height : tiles.y1;
	if (first->twin != 0) {
		covered = box_holds(first->kills, (struct later_box){ 0, 0, first->width, first->height });
	} else if (shown && !first->clear && !first->blend && box_holds(first->box, (struct later_box){ 0, 0, first->width, first->height })) {
		/*
		 * The picture that is shown, and the first draw goes over all of it without looking at what was there: the edge
		 * of black around a wallpaper that has been moved a little, and next the wallpaper. CoreAnimation draws all of
		 * the picture then, or it would have held that draw to the part that it does.
		 */
		covered = true;
	} else if (first->slot < 0) {
		/* are all of its tiles' pixels written before any is blended with? */
		for (unsigned i = 0; i < count && !covered; i++) {
			const struct later_op *op = &later.ops[list[i]];

			if (op->clear ? !box_empty(op->box) : !op->blend && op->rects != 0) {
				for (unsigned r = 0; r < op->rects && writes < 24; r++) {
					written[writes++] = op->rect[r];
				}
				covered = boxes_cover(written, writes, tiles);
			}
			if (!op->clear && op->blend && !covered && !boxes_cover(written, writes, op->box)) {
				break;
			}
		}
	}
	for (unsigned i = 0; i < count; i++) {
		if (later.ops[list[i]].itself) {
			glFlush();              /* (what it reads, out of the pass that drew it) */
			break;
		}
	}
	if (later_gl.framebuffer != framebuffer) {
		glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
		later_gl.framebuffer = framebuffer;
	}
	if (covered || first->slot >= 0) {
		static const GLenum colour = GL_COLOR_ATTACHMENT0;
		empty = first->slot < 0;

		if (first->slot >= 0) {
			/* (what is in an atlas already may still be wanted; at the first pass into it there is nothing) */
			struct later_atlas *a = &later.atlases[later.slots[first->slot].atlas];

			empty = a->high >= 0 && !(a->high & 0x10000);
			a->high |= 0x10000;
		}
		if (empty) {
			if (later.check) {
				/* (the software driver leaves the pixels there: a colour nobody can miss) */
				later_scissor(true, tiles);
				glClearColor(1, 0, 1, 1);
				glClear(GL_COLOR_BUFFER_BIT);
			} else {
				glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &colour);
			}
			later.unloaded++;
		}
	}
	for (unsigned i = 0; i < count; i++) {
		later_make(e, &later.ops[list[i]]);
		if (pass_lines() && (error = glGetError()) != 0) {
			const struct later_op *op = &later.ops[list[i]];

			say("gl-later: error %#x: draw %u: program %u, texture %u, %u values, layout %u\n", error, list[i], op->clear ? 0 :
			    op->program->name, op->texture, op->value_count, op->layout);
		}
	}
	later.passes++;
	later.pixels += (uint64_t)box_area(tiles);
	later.loaded += empty ? 0 : (uint64_t)box_area(tiles);
	if (pass_lines()) {
		char text[600] = "";
		size_t used = 0;

		for (unsigned i = 0; i < count && used < sizeof(text) - 60; i++) {
			const struct later_op *op = &later.ops[list[i]];

			used += (size_t)snprintf(text + used, sizeof(text) - used, " %u:%s%u%s<%u%s", list[i], op->clear ? "c" : "p",
			    op->clear ? 0 : op->program->name, op->blend || op->clear ? "" : "=", op->read[0].texture, op->read[0].slot >= 0 ? "*" : op->read[0].twin != 0 ? "'" : "");
			if (op->read[1].texture != 0 && !later_noise(&op->read[1])) {
				used += (size_t)snprintf(text + used, sizeof(text) - used, "+%u%s", op->read[1].texture, op->read[1].slot >= 0 ? "*" :
				    op->read[1].twin != 0 ? "'" : "");
			}
		}
		say("gl-later: pass into %u%s (%dx%d): %s, %d,%d+%dx%d; %u draws:%s\n", first->texture, first->slot >= 0 ? "*" : first->twin != 0 ? "'" : "", width, height,
		    empty ? "new" : "kept", all.x0, all.y0, all.x1 - all.x0, all.y1 - all.y0, count, text);
	}
}

static void
later_begin(struct eagl *e)
{
	memset(&later_gl, 0, sizeof(later_gl));
	later_gl.framebuffer = ~0u;
	later_gl.program = ~0u;
	for (unsigned i = 0; i < 4; i++) {
		later_gl.bound[i] = e->bound[i];
	}
	later_gl.unit = e->unit;
	memcpy(later_gl.view, later.view, sizeof(later_gl.view));
	memcpy(later_gl.box, later.box, sizeof(later_gl.box));
	later_gl.blend = later.blend;
	later_gl.scissor = later.scissor;
	later_gl.source = later.source;
	later_gl.destination = later.destination;
	later_gl.layout = -1;
}

/* Everything as CoreAnimation has it. */
static void
later_end(struct eagl *e, const bool on[8])
{
	if (later_gl.framebuffer != ~0u) {
		glBindFramebuffer(GL_FRAMEBUFFER, e->framebuffer);
	}
	if (later_gl.program != ~0u) {
		glUseProgram(e->program);
	}
	for (unsigned i = 0; i < 4; i++) {
		if (later_gl.bound[i] != e->bound[i]) {
			if (later_gl.unit != i) {
				glActiveTexture(GL_TEXTURE0 + i);
				later_gl.unit = i;
			}
			glBindTexture(GL_TEXTURE_2D, e->bound[i]);
		}
	}
	if (later_gl.unit != e->unit) {
		glActiveTexture(GL_TEXTURE0 + e->unit);
	}
	if (memcmp(later_gl.view, later.view, sizeof(later.view)) != 0) {
		glViewport(later.view[0], later.view[1], later.view[2], later.view[3]);
	}
	if (memcmp(later_gl.box, later.box, sizeof(later.box)) != 0) {
		glScissor(later.box[0], later.box[1], later.box[2], later.box[3]);
	}
	if (later_gl.scissor != later.scissor) {
		(later.scissor ? glEnable : glDisable)(GL_SCISSOR_TEST);
	}
	if (later_gl.blend != later.blend) {
		(later.blend ? glEnable : glDisable)(GL_BLEND);
	}
	if (later_gl.source != later.source || later_gl.destination != later.destination) {
		glBlendFunc(later.source, later.destination);
	}
	glClearColor(e->clear_colour[0], e->clear_colour[1], e->clear_colour[2], e->clear_colour[3]);
	if (later_gl.layout >= 0) {
		for (GLuint i = 0; i < 8; i++) {
			if (e->arrays[i].stride != 0 || e->arrays[i].pointer != NULL) {
				glVertexAttribPointer(i, e->arrays[i].size, e->arrays[i].type, later.arrays[i].normalized, e->arrays[i].stride,
				    e->arrays[i].pointer);
			}
			if (later.arrays[i].on != on[i]) {
				(on[i] ? glEnableVertexAttribArray : glDisableVertexAttribArray)(i);
				later.arrays[i].on = on[i];
			}
		}
	}
}

/* gllater=check: the textures that are drawn into, before and after. */
static struct { GLuint texture; int width, height; bool held; uint32_t *before, *better; } later_seen[32];
static unsigned later_seen_count;

static void
later_read_all(struct eagl *e, bool better)
{
	if (e->reader == 0) {
		glGenFramebuffers(1, &e->reader);
	}
	glBindFramebuffer(GL_FRAMEBUFFER, e->reader);
	for (unsigned i = 0; i < later_seen_count; i++) {
		size_t size = (size_t)later_seen[i].width * (size_t)later_seen[i].height * 4;
		uint32_t *to = malloc(size);

		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, later_seen[i].texture, 0);
		glReadPixels(0, 0, later_seen[i].width, later_seen[i].height, GL_RGBA, GL_UNSIGNED_BYTE, to);
		*(better ? &later_seen[i].better : &later_seen[i].before) = to;
	}
}

static void
later_check(struct eagl *e)
{
	/* the picture as it was, everything drawn again in CoreAnimation's order, and compared */
	later_read_all(e, true);
	glActiveTexture(GL_TEXTURE0);
	for (unsigned i = 0; i < later_seen_count; i++) {
		glBindTexture(GL_TEXTURE_2D, later_seen[i].texture);
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, later_seen[i].width, later_seen[i].height, GL_RGBA, GL_UNSIGNED_BYTE, later_seen[i].before);
	}
	glActiveTexture(GL_TEXTURE0 + e->unit);
	for (unsigned i = 0; i < 4; i++) {
		glActiveTexture(GL_TEXTURE0 + i);
		glBindTexture(GL_TEXTURE_2D, e->bound[i]);
	}
	glActiveTexture(GL_TEXTURE0 + e->unit);
}

/* The draws of a texture (0: of all), as they came. */
static void
later_tell(GLuint texture)
{
	for (unsigned i = 0; i < later.count; i++) {
		const struct later_op *op = &later.ops[i];
		char text[600] = "";
		size_t used = 0;

		if (op->texture != texture && texture != 0) {
			continue;
		}
		if (!op->clear) {
			used += (size_t)snprintf(text + used, sizeof(text) - used, " by %#x %#x%s", op->source, op->destination, op->rects == 0 ? ", askew" : "");
			for (unsigned r = 0; r < op->rects && r < 5; r++) {
				const struct later_box b = op->rect[r];

				used += (size_t)snprintf(text + used, sizeof(text) - used, " [%d,%d+%dx%d]", b.x0, b.y0, b.x1 - b.x0, b.y1 - b.y0);
			}
		}
		for (unsigned r = 0; r < 4 && !op->clear; r++) {
			const struct later_box b = op->read[r].box;

			if (op->read[r].texture != 0) {
				used += (size_t)snprintf(text + used, sizeof(text) - used, "; reads %u code %#x %d,%d+%dx%d", op->read[r].texture,
				    op->read[r].code, b.x0, b.y0, b.x1 - b.x0, b.y1 - b.y0);
			}
		}
		say("gl-later:   %u: into %u: %s %u%s at %d,%d+%dx%d, writes over %d,%d+%dx%d%s\n", i, op->texture, op->clear ? "clear" : "program",
		    op->clear ? 0 : op->program->name, op->blend ? " blended" : "", op->box.x0, op->box.y0, op->box.x1 - op->box.x0,
		    op->box.y1 - op->box.y0, op->kills.x0, op->kills.y0, op->kills.x1 - op->kills.x0, op->kills.y1 - op->kills.y0, text);
	}
}

static void
later_compare(struct eagl *e)
{
	if (e->reader == 0) {
		glGenFramebuffers(1, &e->reader);
	}
	glBindFramebuffer(GL_FRAMEBUFFER, e->reader);
	for (unsigned i = 0; i < later_seen_count; i++) {
		size_t pixels = (size_t)later_seen[i].width * (size_t)later_seen[i].height, wrong = 0;
		uint32_t *right = malloc(pixels * 4);
		int most = 0, at = 0;
		struct later_box where = { 0, 0, 0, 0 };
		const struct later_box part = later_texture(later_seen[i].texture)->part;

		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, later_seen[i].texture, 0);
		glReadPixels(0, 0, later_seen[i].width, later_seen[i].height, GL_RGBA, GL_UNSIGNED_BYTE, right);
		for (size_t n = 0; n < pixels && !later_seen[i].held; n++) {
			if (!box_empty(part) && ((int)(n % (size_t)later_seen[i].width) >= part.x1 || (int)(n / (size_t)later_seen[i].width) >= part.y1)) {
				continue;       /* (later_part_only(): nobody wants the rest) */
			}
			/* (the picture that is shown, but for the fourth channel: later_rounds()) */
			if (((right[n] ^ later_seen[i].better[n]) & (later_texture(later_seen[i].texture)->image ? 0xffffff : 0xffffffff)) != 0) {
				int x = (int)(n % (size_t)later_seen[i].width), y = (int)(n / (size_t)later_seen[i].width);
				const uint8_t *a = (const uint8_t *)&right[n], *b = (const uint8_t *)&later_seen[i].better[n];

				for (unsigned c = 0; c < (later_texture(later_seen[i].texture)->image ? 3 : 4); c++) {
					int off = abs((int)a[c] - (int)b[c]);

					later.off[off < 7 ? off : 7]++;
					at = off > most ? (int)n : at;
					most = off > most ? off : most;
				}
				where = box_both(where, (struct later_box){ x, y, x + 1, y + 1 });
				wrong++;
			}
		}
		later.checked++;
		if (wrong != 0 && most <= (later.full ? 1 : later.near)) {
			later.rounded++;
			later.rounded_pixels += wrong;
		} else if (wrong != 0) {
			later.wrong++;
			if (later.lines++ < 200) {
				say("gl-later: WRONG: texture %u (%dx%d): %zu pixels, by %d at most, within %d,%d+%dx%d\n", later_seen[i].texture,
				    later_seen[i].width, later_seen[i].height, wrong, most, where.x0, where.y0, where.x1 - where.x0, where.y1 - where.y0);
				for (int x = at % later_seen[i].width - 8 < 0 ? 0 : at % later_seen[i].width - 8, y = at / later_seen[i].width, k = 0; k < 24 &&
				    x + k < later_seen[i].width; k += 4) {
					const uint32_t *a = &right[y * later_seen[i].width + x + k], *b = &later_seen[i].better[y * later_seen[i].width + x + k];

					say("gl-later:   at %d,%d: %08x %08x %08x %08x, not %08x %08x %08x %08x\n", x + k, y, b[0], b[1], b[2], b[3], a[0], a[1], a[2], a[3]);
				}
				/* where, in 8 x 16 parts of the box: how many are more than a little off, and by how much at most */
				for (int row = 0; row < 16; row++) {
					char text[200] = "";
					size_t used = 0;

					for (int column = 0; column < 8; column++) {
						int worst = 0, many = 0;

						for (int y = where.y0 + (where.y1 - where.y0) * row / 16; y < where.y0 + (where.y1 - where.y0) * (row + 1) / 16; y++) {
							for (int x = where.x0 + (where.x1 - where.x0) * column / 8; x < where.x0 + (where.x1 - where.x0) * (column + 1) / 8; x++) {
								const uint8_t *a = (const uint8_t *)&right[y * later_seen[i].width + x];
								const uint8_t *b = (const uint8_t *)&later_seen[i].better[y * later_seen[i].width + x];
								int off = 0;

								for (unsigned c = 0; c < 4; c++) {
									off = abs((int)a[c] - (int)b[c]) > off ? abs((int)a[c] - (int)b[c]) : off;
								}
								many += off > later.near;
								worst = off > worst ? off : worst;
							}
						}
						used += (size_t)snprintf(text + used, sizeof(text) - used, "%6d:%3d", many, worst);
					}
					say("gl-later:   %s\n", text);
				}
				later_tell(later_seen[i].texture);
			}
		}
		free(right);
		free(later_seen[i].before);
		free(later_seen[i].better);
		later_seen[i].before = later_seen[i].better = NULL;
	}
}

/* Can all that is left for this place be drawn there now, given what is done? */
static bool
later_all_ready(uint32_t (*before)[LATER_WORDS], const uint32_t *undone, int where, unsigned from)
{
	uint32_t taken[LATER_WORDS];

	memset(taken, 0, sizeof(taken));
	for (unsigned i = from; i < later.count; i++) {
		if ((undone[i / 32] >> (i % 32) & 1) == 0 || later_where(&later.ops[i]) != where) {
			continue;
		}
		for (unsigned w = 0; w <= i / 32; w++) {
			if ((before[i][w] & undone[w] & ~taken[w]) != 0) {
				return false;
			}
		}
		taken[i / 32] |= 1u << (i % 32);
	}
	return true;
}

/* How many pixels' tiles are still to be drawn there. */
static int
later_rest(const uint32_t *undone, int where)
{
	struct later_box all = { 0, 0, 0, 0 };

	for (unsigned i = 0; i < later.count; i++) {
		if ((undone[i / 32] >> (i % 32) & 1) != 0 && later_where(&later.ops[i]) == where) {
			all = box_both(all, later_place(&later.ops[i]));
		}
	}
	return box_area(all);
}

/* The twin that holds a texture's contents is free again. */
static void
later_let_go(GLuint name)
{
	struct later_texture *t = later_texture(name);

	if (t != NULL && t->held != 0) {
		later.twins[t->held - 1].of = 0;
		t->held = 0;
	}
}

/* A texture gets back what a twin of it holds. */
static void
later_give_back(struct eagl *e, GLuint name)
{
	struct later_texture *t = later_texture(name);
	const struct later_twin *twin = &later.twins[t->held - 1];
	bool scissor = glIsEnabled(GL_SCISSOR_TEST);
	GLint read = 0, draw = 0;
	static GLuint into;

	if (twin->texture != 0) {
		glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
		glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
		if (into == 0) {
			glGenFramebuffers(1, &into);
		}
		glBindFramebuffer(GL_READ_FRAMEBUFFER, twin->framebuffer);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, into);
		glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, name, 0);
		if (scissor) {
			glDisable(GL_SCISSOR_TEST);
		}
		glBlitFramebuffer(0, 0, twin->width, twin->height, 0, 0, twin->width << twin->shift, twin->height << twin->shift, GL_COLOR_BUFFER_BIT,
		    0x2601 /* GL_LINEAR */);
		if (scissor) {
			glEnable(GL_SCISSOR_TEST);
		}
		glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw);
		later.given_back++;
		if (pass_lines()) {
			say("gl-later: %u (%dx%d) gets its contents back; op %u of %u; %s\n", name, t->width, t->height, later.giving, later.count, eagl_slot_name(e->last_slot * 8));
		}
	}
	(void)e;
	later_let_go(name);
}

/* gllater=check: a twin beside the texture itself, where that has the same in it: down the middle. */
static void
later_check_twins(struct eagl *e, const struct later_op *drawn, unsigned count)
{
	uint32_t twin[12][4], full[12][4];

	for (unsigned i = 0; i < count; i++) {
		const struct later_twin *t = drawn[i].twin != 0 ? &later.twins[drawn[i].twin - 1] : NULL;

		if (t == NULL || !drawn[i].clear || drawn[i].dead) {
			continue;
		}
		glBindFramebuffer(GL_FRAMEBUFFER, e->reader);
		for (int k = 0; k < 12; k++) {
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->texture, 0);
			glReadPixels(t->width / 2, t->height * k / 12, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, twin[k]);
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, drawn[i].texture, 0);
			glReadPixels(t->width / 2 << t->shift, t->height * k / 12 << t->shift, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, full[k]);
		}
		for (int k = 0; k < 12; k++) {
			if (k >= 6) {
				int y = (1080 >> t->shift) - 8 + k;

				memset(twin[k], 0, sizeof(twin[k]));
				memset(full[k], 0, sizeof(full[k]));
				glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->texture, 0);
				glReadPixels(t->width / 2, y, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, twin[k]);
				glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, drawn[i].texture, 0);
				glReadPixels(t->width / 2 << t->shift, y << t->shift, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, full[k]);
			}
		}
		say("gl-later: twin of %u (%dx%d as %dx%d, %s):\n", drawn[i].texture, drawn[i].width, drawn[i].height, t->width, t->height,
		    later_texture(drawn[i].texture)->held == drawn[i].twin ? "held" : "written over");
		for (int k = 0; k < 12; k++) {
			say("gl-later:   %08x %08x, itself %08x %08x\n", twin[k][0], twin[k][1], full[k][0], full[k][1]);
		}
	}
}

/* All that waits is drawn. */
static void
later_run(struct eagl *e, unsigned why)
{
	static uint32_t before[LATER_OPS][LATER_WORDS];
	static uint16_t list[LATER_OPS];
	static unsigned told;
	uint32_t undone[LATER_WORDS];
	bool on[8];
	unsigned left = 0, count = later.count, came = count;
	int where = 0;
	GLuint last = 0;
	uint64_t began = now_us();

	if (count == 0) {
		return;
	}
	later.because[why]++;
	later.runs++;
	for (unsigned i = 0; i < 8; i++) {
		on[i] = later.arrays[i].on;
	}
	later.slot_count = 0;
	for (unsigned i = 0; i < LATER_ATLASES; i++) {
		later.atlases[i].of = 0;
		later.atlases[i].x = later.atlases[i].y = later.atlases[i].high = 0;
	}
	for (unsigned i = 0; i < count; i++) {
		if (later.ops[i].texture != last) {
			later.was_passes++;
			last = later.ops[i].texture;
		}
	}
	later_begin(e);
	later.running = true;
	/* (as they came, for the check: it draws them again, and what follows changes them) */
	static struct later_op *as_came;
	static float *values_came;
	unsigned values_were = 0;
	if (later.check) {
		later_seen_count = 0;
		for (unsigned i = 0; i < count; i++) {
			unsigned n;

			for (n = 0; n < later_seen_count && later_seen[n].texture != later.ops[i].texture; n++) {
			}
			if (n == later_seen_count && n < 32) {
				later_seen[n].texture = later.ops[i].texture;
				later_seen[n].width = later.ops[i].width;
				later_seen[n].height = later.ops[i].height;
				later_seen[n].held = false;
				later_seen_count++;
			}
		}
		later_read_all(e, false);
		as_came = as_came != NULL ? as_came : malloc(sizeof(later.ops));
		values_came = values_came != NULL ? values_came : malloc(sizeof(later.values));
		memcpy(as_came, later.ops, count * sizeof(later.ops[0]));
		memcpy(values_came, later.values, later.value_used * sizeof(float));
		values_were = later.value_used;
	}
	if (pass_lines() && (told++ > 40 && (told % 8 == 3 || count > 170))) {
		later_tell(0);
	}
	if (!later.same) {
		if (!later.square) {
			later_round();
		}
		later_leave_out();
		if (!later.real) {
			later_fold(e);
			later_leave_out();
		}
		if (!later.full) {
			later_shrink();
		}
		if (!later.still) {
			later_move();
		}
		if (!later.split) {
			later_again();
			count = later.count;
		}
	}
	later_owe_clears();
	memset(undone, 0, sizeof(undone));
	for (unsigned i = 0; i < count; i++) {
		struct later_op *op = &later.ops[i];

		if (op->dead) {
			continue;
		}
		memset(before[i], 0, sizeof(before[i]));
		for (unsigned j = 0; j < i; j++) {
			if (!later.ops[j].dead && (later.same || later_after(&later.ops[j], op))) {
				before[i][j / 32] |= 1u << (j % 32);
			}
		}
		undone[i / 32] |= 1u << (i % 32);
		left++;
		later_redirect(op);
	}
	while (left != 0) {
		unsigned n = 0, tried = 0;
		int fallback = 0, not_yet[32], rest, least = 0;
		bool chosen = false, shown = false, waits = false;

		/*
		 * The next to draw into: something of CoreAnimation's own before the picture that is shown, as long as there is
		 * any. Something large only when all that goes into it can be drawn at once; if there is nothing else, then it is.
		 */
		for (unsigned round = 0; round < 2 && !chosen; round++) {
			for (unsigned i = 0; i < count && !chosen; i++) {
				const struct later_op *op = &later.ops[i];
				bool ready = (undone[i / 32] >> (i % 32) & 1) != 0 && (later_texture(op->texture)->image && op->slot < 0) == (round != 0),
				    known = false;

				for (unsigned w = 0; ready && w <= i / 32; w++) {
					ready = (before[i][w] & undone[w]) == 0;
				}
				if (!ready) {
					continue;
				}
				where = later_where(op);
				if (round == 0 && op->slot < 0 && (long)op->width * op->height >= LATER_LARGE) {
					for (unsigned k = 0; k < tried; k++) {
						known |= not_yet[k] == where;
					}
					if (known) {
						continue;
					}
					rest = later_rest(undone, where);
					if (tried < 32 && rest >= LATER_LARGE / 4 && !later_all_ready(before, undone, where, i)) {
						not_yet[tried++] = where;
						if (!waits || rest < least) {
							fallback = where;
							least = rest;
						}
						waits = true;
						continue;
					}
				}
				chosen = true;
				shown = round != 0;
			}
			if (!chosen && waits) {
				where = fallback;
				chosen = true;
			}
		}
		if (!chosen) {
			say("hakios-gl: later: no order for %u draws\n", left);        /* (cannot be: the first left waits for none) */
			break;
		}
		/* and all that can be drawn there now, those that wait only for these included */
		{
			uint32_t taken[LATER_WORDS];

			memset(taken, 0, sizeof(taken));
			for (unsigned i = 0; i < count; i++) {
				bool ready = (undone[i / 32] >> (i % 32) & 1) != 0 && later_where(&later.ops[i]) == where;

				for (unsigned w = 0; ready && w <= i / 32; w++) {
					/* (one that reads its own texture must find there what the others have stored) */
					ready = (before[i][w] & undone[w] & ~(later.ops[i].itself ? 0 : taken[w])) == 0;
				}
				if (ready) {
					list[n++] = (uint16_t)i;
					taken[i / 32] |= 1u << (i % 32);
				}
			}
			for (unsigned w = 0; w < LATER_WORDS; w++) {
				undone[w] &= ~taken[w];
			}
		}
		later_pass(e, list, n, shown);
		left -= n;
	}
	if (later.check) {
		static struct later_op *drawn;

		drawn = drawn != NULL ? drawn : malloc(sizeof(later.ops));
		memcpy(drawn, later.ops, count * sizeof(later.ops[0]));
		later_check(e);
		memcpy(later.ops, as_came, came * sizeof(later.ops[0]));
		memcpy(later.values, values_came, values_were * sizeof(float));
		for (unsigned i = 0; i < 4; i++) {
			later_gl.bound[i] = e->bound[i];
		}
		later_gl.unit = e->unit;
		later_gl.framebuffer = ~0u;
		for (unsigned i = 0; i < came; i++) {
			GLuint framebuffer = later_framebuffer(&later.ops[i]);

			if (later_gl.framebuffer != framebuffer) {
				glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
				later_gl.framebuffer = framebuffer;
			}
			if (later.ops[i].itself) {
				glFlush();
			}
			later_make(e, &later.ops[i]);
		}
		for (unsigned n = 0; n < later_seen_count; n++) {
			later_seen[n].held = later_texture(later_seen[n].texture)->held != 0 || later_texture(later_seen[n].texture)->loan != 0;   /* (it is not to have them) */
		}
		later_check_twins(e, drawn, count);
		later_compare(e);
		later_gl.framebuffer = 0;
		memcpy(later.ops, drawn, count * sizeof(later.ops[0]));
	}
	later_end(e, on);
	later.running = false;
	for (unsigned i = 0; i < count; i++) {
		later_texture(later.ops[i].texture)->waiting = 0;
		for (unsigned r = 0; r < 4; r++) {
			if (later.ops[i].read[r].texture != 0) {
				later_texture(later.ops[i].read[r].texture)->waiting = 0;
			}
		}
	}
	later.count = later.vertex_used = later.index_used = later.value_used = later.part_used = 0;
	later_copy.at = later_mask.at = ~0u;
	later_delete_over();
	later.flushes = 0;
	later.us += now_us() - began;
	if (pass_lines()) {
		say("gl-later: run: %u draws, because of: %s; %llu us\n", count, later_why[why], now_us() - began);
	}
}

/* Before anything that is not followed: what waits is drawn, and Mesa has what CoreAnimation has given. */
static void
later_all(struct eagl *e, unsigned why)
{
	if (later_for(e)) {
		if (why == LATER_CALL && later.count != 0) {
			later.call[e->last_slot % SLOTS]++;
		}
		later_run(e, why);
		for (unsigned i = 0; i < LATER_TWINS && (why == LATER_CALL || why == LATER_DRAW); i++) {
			if (later.twins[i].of != 0) {
				later_give_back(e, later.twins[i].of);
			}
		}
		for (unsigned i = 0; i < LATER_LOANS && (why == LATER_CALL || why == LATER_DRAW); i++) {
			if (later.loans[i].texture != 0) {
				later_real(e, later.loans[i].texture);
			}
		}
		later_catch_up(e);
	}
}

/* CoreAnimation deletes a texture. False: not yet, somebody reads it still. */
static bool
later_delete(struct eagl *e, GLuint name)
{
	struct later_texture *t = later_texture(name);

	if (later.count != 0 && (t == NULL || t->waiting != 0)) {
		later_run(e, LATER_DELETED);
	}
	later_let_go(name);
	if (t != NULL && t->loan != 0) {
		later_settled(t->loan - 1);
	}
	if (t != NULL && t->lent != 0) {
		for (unsigned i = 0; i < LATER_LOANS; i++) {
			later.loans[i].gone |= later.loans[i].texture != 0 && later.loans[i].from == name;
		}
		return false;
	}
	later_forget(name);
	return true;
}

/* Does a draw that waits go into this framebuffer? */
static bool
later_names(GLuint framebuffer)
{
	for (unsigned i = 0; i < later.count; i++) {
		if (later.ops[i].framebuffer == framebuffer) {
			return true;
		}
	}
	return false;
}

/*
 * CoreAnimation flushes: may what waits go on waiting? If nothing of it is in a picture that is read from its own surface:
 * only in the one whose frames go into the display's surface by tvpi_gl_copy_surface(), which draws first.
 */
static bool
later_waits(struct eagl *e)
{
	if (!later_for(e) || later.count == 0 || later.flushes >= LATER_FLUSHES) {
		return false;
	}
	for (unsigned i = 0; i < e->image_count; i++) {
		const struct image *image = &e->images[i];

		if (image->target && image->drawn && !((image->mirror != 0 || later_soft) && image->displayed &&
		    image->unshown < UNSHOWN_MOST && !mirror_always)) {
			return false;
		}
	}
	return true;
}

static void
later_report(struct eagl *e)
{
	char text[400] = "";
	size_t used = 0;

	(void)e;
	if (later.on) {
		for (unsigned i = 0; i < 64 && used < sizeof(text) - 30; i++) {
			if (later.refused[i] != 0) {
				used += (size_t)snprintf(text + used, sizeof(text) - used, " line %u: %u;", i, later.refused[i]);
			}
		}
		for (unsigned i = 0; i < SLOTS && used < sizeof(text) - 60; i++) {
			if (later.call[i] != 0) {
				used += (size_t)snprintf(text + used, sizeof(text) - used, " %s: %u;", eagl_slot_name(i * 8), later.call[i]);
			}
		}
		if (used != 0) {
			say("hakios-gl:   later: not followed:%s\n", text);
		}
		text[used = 0] = 0;
		memset(later.refused, 0, sizeof(later.refused));
		memset(later.call, 0, sizeof(later.call));
	}
	if (!later.on || later.runs == 0) {
		return;
	}
	for (unsigned i = 0; i < sizeof(later_why) / sizeof(later_why[0]); i++) {
		if (later.because[i] != 0) {
			used += (size_t)snprintf(text + used, sizeof(text) - used, " %s %u;", later_why[i], later.because[i]);
		}
	}
	say("hakios-gl:   later: %u times all that waited was drawn (%s): %u draws made, %u left out; %u passes, not %u, %u of them "
	    "loading nothing; %u uses of a texture moved, %u drawn smaller; %u corners rounded without a copy, %u copies read where they are from, %u draws made again; %llu.%llu megapixels of tiles stored, %llu.%llu loaded; %u twins given back; %llu us each\n", later.runs, text + (text[0] == ' '), later.drawn,
	    later.dead, later.passes, later.was_passes, later.unloaded, later.moved, later.shrunk, later.rounded_off, later.folded, later.again, later.pixels / 1000000,
	    later.pixels / 100000 % 10, later.loaded / 1000000, later.loaded / 100000 % 10, later.given_back, later.us / later.runs);
	if (later.check) {
		say("gl-later: check: %u textures compared, %u wrong; %u with colours a little off (%llu pixels; colours off by 1 to 7: %u %u %u %u %u %u %u)\n",
		    later.checked, later.wrong, later.rounded, later.rounded_pixels, later.off[1], later.off[2], later.off[3], later.off[4], later.off[5],
		    later.off[6], later.off[7]);
	}
	later.runs = later.drawn = later.dead = later.passes = later.was_passes = later.unloaded = later.moved = later.shrunk = later.given_back = later.rounded_off = later.folded = later.again = 0;
	later.pixels = later.loaded = later.us = 0;
	memset(later.because, 0, sizeof(later.because));
}
#endif
