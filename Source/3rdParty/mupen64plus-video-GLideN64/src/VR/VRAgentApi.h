#ifndef VR_AGENT_API_H
#define VR_AGENT_API_H

/* GLideN64 VR functions for a frontend's agent server (RMG's Agent Server):
 * captures of the draws the VR element system places, previews that hide
 * some of them, and the game's element rules edited in a session that is
 * written to the rules file only when saved (VRElements.h).
 *
 * Optional plugin exports, looked up by name. Call them on the thread that
 * runs the display lists (the emulation thread: RMG calls them from the core's
 * agent tick), never during a display list. */

#include <stdint.h>

/* 2: VRAgent_CaptureEx (the draw map), VRAgent_GetDrawMap, VRAgent_Notice
 * 3: rules on the depth compare (vragent_rule.depth, VRAgent_SetRuleEx) */
#define VRAGENT_VERSION 3

/* vr::ElementKind */
enum {
	VRAGENT_KIND_NONE = 0,
	VRAGENT_KIND_SCENE,      /* 3D in the game camera's view */
	VRAGENT_KIND_INSET,      /* 3D in a small viewport */
	VRAGENT_KIND_FLAT,       /* orthographic triangles */
	VRAGENT_KIND_TEXRECT,    /* texture rectangle */
	VRAGENT_KIND_FILLRECT    /* fill rectangle */
};

/* vr::Placement */
enum {
	VRAGENT_PLACE_AUTO = 0,     /* no rule; for a rule: remove it */
	VRAGENT_PLACE_SCENE,        /* 3D in the world (automatic only) */
	VRAGENT_PLACE_SCREEN,       /* on the virtual screen */
	VRAGENT_PLACE_BACKGROUND,   /* at infinity */
	VRAGENT_PLACE_WHOLE_VIEW,   /* over the eye's whole view, as the game drew it */
	VRAGENT_PLACE_HIDDEN,
	VRAGENT_PLACE_BACKDROP      /* at infinity, without the background mode's fill
	                               around it (rules only) */
};

/* vr::Match: what of a signature a rule compares (kind and after_3d always) */
enum {
	VRAGENT_MATCH_TEXTURE_COMBINER = 0,
	VRAGENT_MATCH_TEXTURE,
	VRAGENT_MATCH_COMBINER
};

/* vr::DepthFilter: a rule's condition on the draw's depth compare (the
 * render mode's Z_CMP bit, other mode L bit 4) */
enum {
	VRAGENT_DEPTH_ANY = 0,
	VRAGENT_DEPTH_ON,            /* only draws that compare depth */
	VRAGENT_DEPTH_OFF            /* only draws that don't */
};

/* What a draw shows (vr::Signature) */
typedef struct {
	int32_t kind;          /* VRAGENT_KIND_* */
	int32_t after_3d;      /* the frame's 3D was drawn before it */
	uint64_t texture;      /* the texture's cache key; 0 without texture */
	uint64_t combiner;     /* the combiner mux; fill rects: 0x8000000000000000 | fill colour */
} vragent_signature;

typedef struct {
	uint32_t size;               /* sizeof(vragent_info), set by the caller */
	char rom_name[64];           /* names the rules file */
	char rules_path[512];        /* empty: rules are not saved */
	uint32_t rules;              /* in effect: the file's with the session's edits */
	uint32_t file_rules;         /* in the file */
	uint32_t session_edits;      /* unsaved agent edits */
	uint32_t session_dropped;    /* times a picker change dropped the session's edits */
	uint32_t game_frames;        /* game frames since the ROM started */
	int32_t capture_state;       /* 0 none, 1 waiting for a frame to start, 2 recording, 3 done */
	uint32_t capture_id;         /* the last capture asked for */
	uint32_t capture_frames;     /* frames it asked for */
	uint32_t captured_frames;    /* frames recorded */
	uint32_t immersive_frames;   /* of those, frames with draws placed (immersive pictures) */
	uint32_t draws;              /* draws recorded */
	uint32_t dropped;            /* draws past the limit */
	int32_t preview_mode;        /* 0 none, 1 skip (hide the matching draws), 2 isolate (hide the others) */
	uint32_t preview_matchers;
} vragent_info;

typedef struct {
	uint32_t frame;              /* in the capture, from 0 */
	uint32_t index;              /* in its frame, in drawing order */
	vragent_signature signature;
	int32_t automatic;           /* VRAGENT_PLACE_*: what vr::Stereo would do */
	int32_t rule;                /* the matching rule's placement; VRAGENT_PLACE_AUTO without rule */
	int32_t rule_match;          /* that rule's VRAGENT_MATCH_*; -1 without rule */
	int32_t rule_session;        /* that rule is an unsaved agent edit */
	int32_t previewed;           /* hidden by the preview */
	int32_t placement;           /* the result: the rule's, else the automatic one; HIDDEN when previewed */
	float bounds[4];             /* where the game drew it, N64 pixels of the picture: x0, y0, x1, y1 */
	float viewport[4];           /* the game's viewport: x, y, width, height in N64 pixels */
	uint32_t vertices;           /* vertices drawn (4 for a rect) */
	uint32_t color_image;        /* the picture's RDRAM address */
	uint32_t color_width;        /* its width in pixels */
	uint32_t cycle_type;         /* 0 1-cycle, 1 2-cycle, 2 copy, 3 fill */
	uint64_t mux;                /* the combiner mux */
	uint32_t other_mode_h, other_mode_l;
	uint32_t fill_color;
	int32_t tex_tile;            /* the tile of the signature's texture, -1 none */
	uint32_t tex_address;        /* its RDRAM address */
	uint32_t tex_width, tex_height;
	uint32_t tex_format;         /* G_IM_FMT_*: 0 RGBA, 1 YUV, 2 CI, 3 IA, 4 I */
	uint32_t tex_bits;           /* G_IM_SIZ_*: 0 4-bit, 1 8, 2 16, 3 32 */
	uint32_t tex_palette;
	int32_t tex_frame_buffer;    /* the texture is a frame buffer drawn by the game */
} vragent_draw;

typedef struct {
	vragent_signature signature;
	int32_t match;               /* VRAGENT_MATCH_* */
	int32_t placement;           /* VRAGENT_PLACE_*; AUTO: a file rule the session removes */
	int32_t origin;              /* 0 the file, 1 an agent edit (new or changed), 2 a file rule the session removes */
	int32_t depth;               /* VRAGENT_DEPTH_* (version 3; version 2's struct ends before it) */
} vragent_rule;

/* A preview selects the draws whose signature has these fields equal */
#define VRAGENT_FIELD_KIND     1u
#define VRAGENT_FIELD_AFTER_3D 2u
#define VRAGENT_FIELD_TEXTURE  4u
#define VRAGENT_FIELD_COMBINER 8u
typedef struct {
	uint32_t fields;
	vragent_signature signature;
} vragent_matcher;

/* VRAgent_CaptureEx flags */
#define VRAGENT_CAPTURE_DRAW_MAP 1u

/* vragent_draw_map.state */
enum {
	VRAGENT_MAP_NONE = 0,        /* no draw map asked for */
	VRAGENT_MAP_RECORDING,       /* waiting for the picture, or drawing it */
	VRAGENT_MAP_DONE,            /* the picture was presented: the map is complete */
	VRAGENT_MAP_NO_PICTURE       /* frames went by without an immersive picture (the screen layer, no VR) */
};

/* Which draw is on top in each cell of an eye's picture (VRAGENT_CAPTURE_DRAW_MAP).
 * The cells cover the whole eye image of an immersive picture: the game's
 * frame buffer, which the presenter stretches over the eye's view. */
typedef struct {
	uint32_t size;               /* sizeof(vragent_draw_map), set by the caller */
	int32_t state;               /* VRAGENT_MAP_* */
	uint32_t width, height;      /* cells */
	uint32_t picture_width;      /* the picture's size in N64 pixels */
	uint32_t picture_height;
	uint32_t color_image;        /* its RDRAM address */
	uint64_t frame_id;           /* the views it was drawn with (m64p_vr_submit.frame_id) */
	uint32_t draws;              /* draws recorded into it */
	uint32_t mapped;             /* of those, draws on top in at least one cell of this eye */
	uint32_t samples;            /* readbacks of this eye's picture */
	uint32_t milliseconds;       /* time they took */
} vragent_draw_map;

/* Negative results */
#define VRAGENT_ERROR_INPUT -1
#define VRAGENT_ERROR_STATE -2   /* no game, or no rules file */
#define VRAGENT_ERROR_IO    -3

typedef int (*ptr_VRAgent_GetVersion)(void);
/* The state: rules, capture, preview. 0 or an error. */
typedef int (*ptr_VRAgent_GetInfo)(vragent_info *info);
/* Records the draws of the next `frames` game frames (1 to 60) from the start
 * of the next one; the previous capture is dropped. 0 cancels. Returns the
 * capture's id. */
typedef int (*ptr_VRAgent_Capture)(uint32_t frames);
/* Copies up to `count` draws of the last capture from `first`. Returns the
 * number copied. */
typedef int (*ptr_VRAgent_GetDraws)(uint32_t first, vragent_draw *draws, uint32_t count);
/* mode: 0 off, 1 skip, 2 isolate; a draw is selected when any matcher
 * matches it. Lasts until replaced or the ROM closes. */
typedef int (*ptr_VRAgent_SetPreview)(int mode, const vragent_matcher *matchers, uint32_t count);
/* Copies up to `max` rules: those in effect, most specific first, then the
 * file rules the session removes. Returns how many there are. */
typedef int (*ptr_VRAgent_GetRules)(vragent_rule *rules, uint32_t max);
/* An agent edit: the rule for exactly this signature asks for `placement`
 * (VRAGENT_PLACE_SCREEN, _BACKGROUND, _BACKDROP, _WHOLE_VIEW or _HIDDEN), or with
 * VRAGENT_PLACE_AUTO is removed. Applies to the next draws; nothing is saved. */
typedef int (*ptr_VRAgent_SetRule)(const vragent_signature *signature, int match, int placement);
/* Writes the rules in effect to the game's rules file; the edits become the file's. */
typedef int (*ptr_VRAgent_SaveRules)(void);
/* Drops the session's edits: the file's rules again. */
typedef int (*ptr_VRAgent_DiscardRules)(void);

/* Version 2 */
/* VRAgent_Capture with VRAGENT_CAPTURE_* flags. With DRAW_MAP the capture is
 * one picture: the draws into the first immersive picture drawn from the
 * start of the next game frame, until that picture is presented, and for
 * each eye which of them is on top in each cell (VRAgent_GetDrawMap). A draw
 * that leaves a cell's colour as it was is not seen there. */
typedef int (*ptr_VRAgent_CaptureEx)(uint32_t frames, uint32_t flags);
/* The draw map of an eye (0 left, 1 right): `map`, and up to `count` cells,
 * rows top to bottom, each a draw index + 1 (0: none). Returns the number of
 * cells copied. */
typedef int (*ptr_VRAgent_GetDrawMap)(int eye, vragent_draw_map *map, uint16_t *cells, uint32_t count);
/* A line shown in the headset for `milliseconds`, with the picker's overlay. */
typedef int (*ptr_VRAgent_Notice)(const char *text, uint32_t milliseconds);

/* Version 3 */
/* VRAgent_SetRule with a condition on the draws' depth compare (VRAGENT_DEPTH_*):
 * the rule then matches only the draws that compare depth, or only those that
 * don't (Rayman 2's dialogue letters share their combiner with its water,
 * which compares depth). */
typedef int (*ptr_VRAgent_SetRuleEx)(const vragent_signature *signature, int match, int placement, int depth);

#endif /* VR_AGENT_API_H */
