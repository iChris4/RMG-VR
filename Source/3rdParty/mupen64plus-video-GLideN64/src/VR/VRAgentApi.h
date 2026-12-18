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
 * 3: rules on the depth compare (vragent_rule.depth, VRAgent_SetRuleEx)
 * 4: the element picker for a frontend's windows and menus: the last frame's
 *    elements, the picker's state, the user's rules, the game's settings,
 *    texture thumbnails and point picks
 * 5: GLideN64's graphics settings for a frontend's menu (VRAgent_GetGraphics,
 *    VRAgent_SetGraphics) */
#define VRAGENT_VERSION 5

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

/* Version 4: the element picker (VRElements.h) for a frontend's window or VR
 * menu. The numpad keys work on the same state. */

/* An element of the last frame: the draws of one signature (left eye walk) */
typedef struct {
	vragent_signature signature;
	uint32_t draws;
	int32_t automatic;           /* VRAGENT_PLACE_*: its first draw's */
	float bounds[4];             /* all its draws, N64 pixels: x0, y0, x1, y1 */
	int32_t depth_compare;       /* its first draw compares depth */
	int32_t rule;                /* the placement of the rule its first draw matches; AUTO without */
	int32_t rule_match;          /* that rule's VRAGENT_MATCH_*; -1 without rule */
	int32_t rule_depth;          /* its VRAGENT_DEPTH_* */
	int32_t rule_exact;          /* the rule is for exactly this signature (else a broader one matches it) */
	int32_t rule_session;        /* the rule is an unsaved agent edit */
	uint32_t tex_width, tex_height;  /* its first draw's texture; 0 without */
	uint32_t tex_format, tex_bits;   /* G_IM_FMT_*, G_IM_SIZ_* */
	int32_t tex_frame_buffer;    /* the texture is a frame buffer drawn by the game */
	uint32_t tex_address;
} vragent_element;

/* vragent_picker.highlight: how the picked element shows while the picker is on */
enum {
	VRAGENT_HIGHLIGHT_BLINK = 0, /* hidden 0.2 s every 0.6 s */
	VRAGENT_HIGHLIGHT_HIDE,      /* hidden */
	VRAGENT_HIGHLIGHT_ONLY,      /* everything else hidden */
	VRAGENT_HIGHLIGHT_NONE
};

/* vragent_picker.flags */
#define VRAGENT_PICKER_ON         1u  /* the picked element is highlighted */
#define VRAGENT_PICKER_SELECTION  2u  /* an element is picked (selected) */
#define VRAGENT_PICKER_ALL        4u  /* the keys step through 3D elements too */
#define VRAGENT_PICKER_FRONTEND   8u  /* the frontend shows the picker and the notices: no text
                                       * in the eyes, and the picker key asks it to open its menu */

/* VRAgent_SetPicker: what to change */
#define VRAGENT_SET_ON            1u
#define VRAGENT_SET_SELECTION     2u  /* the selection, or none without VRAGENT_PICKER_SELECTION */
#define VRAGENT_SET_ALL           4u
#define VRAGENT_SET_FRONTEND      8u
#define VRAGENT_SET_MATCH        16u
#define VRAGENT_SET_HIGHLIGHT    32u

typedef struct {
	uint32_t size;               /* sizeof(vragent_picker), set by the caller */
	uint32_t flags;              /* VRAGENT_PICKER_* */
	vragent_signature selected;
	int32_t match;               /* VRAGENT_MATCH_* for a new rule */
	int32_t highlight;           /* VRAGENT_HIGHLIGHT_* */
	uint32_t list_frame;         /* the game frame of VRAgent_GetElements' list */
	uint32_t open_requests;      /* times the picker key asked the frontend to open its picker */
	uint32_t notice_serial;      /* changes with each notice */
	uint32_t notice_ms;          /* how long the last one should show */
	char notice[160];            /* the last notice: VRAgent_Notice, or a key's setting change */
} vragent_picker;

/* vragent_game_settings.background_mode: vr::BackgroundMode */
enum {
	VRAGENT_BACKGROUND_BLACK = 0,
	VRAGENT_BACKGROUND_FILL,
	VRAGENT_BACKGROUND_SCALE,
	VRAGENT_BACKGROUND_STRETCH,
	VRAGENT_BACKGROUND_SPHERE,
	VRAGENT_BACKGROUND_TILE
};

/* vragent_game_settings.stored */
enum {
	VRAGENT_STORED_NOWHERE = 0,  /* for the session only */
	VRAGENT_STORED_CONFIG,       /* the frontend's section for the game in the core config */
	VRAGENT_STORED_TEST_FILE     /* the [Game] section of the rules file (M64P_VR_RULES_DIR) */
};

/* The game's VR settings */
typedef struct {
	uint32_t size;               /* sizeof(vragent_game_settings), set by the caller */
	int32_t background_mode;     /* VRAGENT_BACKGROUND_* */
	float background_scale;      /* 1 to 8 */
	float units_per_meter;       /* 0: the [VR] setting */
	float configured_units_per_meter;  /* the [VR] setting (read only) */
	int32_t flat_mode;           /* -1 the [VR] setting; 0 immersive in 3D scenes, 1 the screen, 2 immersive */
	int32_t have_camera_height;  /* else the [VR] setting */
	float camera_height;         /* metres, -10 to 10 */
	int32_t have_camera_forward;
	float camera_forward;
	int32_t stored;              /* VRAGENT_STORED_* (read only) */
} vragent_game_settings;

/* A texture's thumbnail (VRAgent_GetTexture) */
typedef struct {
	uint32_t size;               /* sizeof(vragent_texture), set by the caller */
	uint32_t width, height;      /* the thumbnail's, at most the max asked for */
	uint32_t texture_width, texture_height;  /* the texture's */
} vragent_texture;

/* vragent_pick.state */
enum {
	VRAGENT_PICK_NONE = 0,
	VRAGENT_PICK_WAITING,        /* for the next immersive picture, or drawing it */
	VRAGENT_PICK_DONE,           /* the picture was presented */
	VRAGENT_PICK_NO_PICTURE      /* frames went by without an immersive picture */
};

/* A point pick: every draw that changed the colour at a point of an eye's
 * picture, top first */
typedef struct {
	uint32_t size;               /* sizeof(vragent_pick), set by the caller */
	int32_t state;               /* VRAGENT_PICK_* */
	uint32_t id;
	int32_t eye;
	float u, v;                  /* the point, 0 to 1 over the eye image, v down */
	float x, y;                  /* in N64 pixels of the picture */
	uint32_t draws;              /* draws into the picture in that eye's walk */
	uint32_t found;              /* draws that changed the point */
	uint32_t microseconds;       /* the blits and the readback */
} vragent_pick;

typedef struct {
	vragent_signature signature;
	uint32_t index;              /* its place among the picture's draws in that walk */
	int32_t automatic;           /* VRAGENT_PLACE_* */
	int32_t placement;           /* as drawn: the rule's, else the automatic one */
	int32_t depth_compare;
	float bounds[4];             /* N64 pixels: x0, y0, x1, y1 */
	int32_t warped;              /* its colour reached the point through the background's warp
	                                (a background drawn back at infinity) */
} vragent_pick_draw;

/* The last frame's elements, in drawing order; up to `max` copied. Returns how many there are. */
typedef int (*ptr_VRAgent_GetElements)(vragent_element *elements, uint32_t max);
/* The picker's state, and the last notice */
typedef int (*ptr_VRAgent_GetPicker)(vragent_picker *picker);
/* Changes the parts of the picker's state `fields` names (VRAGENT_SET_*) */
typedef int (*ptr_VRAgent_SetPicker)(const vragent_picker *picker, uint32_t fields);
/* The user's rule change, as with the picker keys: written to the rules file at once; the agent's
 * unsaved edits are dropped. VRAGENT_PLACE_AUTO removes the signature's rule. */
typedef int (*ptr_VRAgent_SetUserRule)(const vragent_signature *signature, int match, int placement, int depth);
typedef int (*ptr_VRAgent_GetGameSettings)(vragent_game_settings *settings);
/* Sets the background mode, background scale and units per metre: applied at once and stored where
 * the game's settings are (vragent_game_settings.stored). The flat mode and the camera are the
 * frontend's to set in its game settings (keys VR_Mode, VR_CameraHeight, VR_CameraForward), read
 * again every second. */
typedef int (*ptr_VRAgent_SetGameSettings)(const vragent_game_settings *settings);
/* A texture of the cache by its key (vragent_signature.texture), scaled to fit max_size x max_size,
 * as RGBA bytes, rows top to bottom, into `rgba` (`bytes` long). Frame buffer textures and textures
 * no longer cached: VRAGENT_ERROR_STATE. */
typedef int (*ptr_VRAgent_GetTexture)(uint64_t texture, uint32_t max_size, vragent_texture *info, uint8_t *rgba,
	uint32_t bytes);
/* Picks at (u, v) of an eye's image (0 left, 1 right) in the next immersive picture. Returns its
 * id; a new pick replaces the last. */
typedef int (*ptr_VRAgent_Pick)(int eye, float u, float v);
/* The last pick, and up to `max` of its draws, top first. Returns the number copied. */
typedef int (*ptr_VRAgent_GetPick)(vragent_pick *pick, vragent_pick_draw *draws, uint32_t max);

/* ------------------------------------------------------------------ version 5 */

/* GLideN64's settings that apply while a game runs (VRGraphics.h), for a frontend's menu. A change is
 * applied at the first VI 0.3 s after the last one (GLideN64 rebuilds its frame buffers, textures and
 * shaders, as after its settings window), so it waits while emulation is paused. */

/* VRAgent_SetGraphics's target: where the change is saved */
enum {
	VRAGENT_GRAPHICS_NOT_SAVED = 0,  /* applied only (tests) */
	VRAGENT_GRAPHICS_ALL_GAMES,      /* the key in GLideN64.ini's current profile */
	VRAGENT_GRAPHICS_THIS_GAME       /* the key in the game's section of the user's GLideN64.custom.ini
	                                    (turning "Use per-game settings" on); the all-games value removes it */
};

/* vragent_graphics_info.game_section: where this game's own settings are */
enum {
	VRAGENT_GRAPHICS_SECTION_NONE = 0,
	VRAGENT_GRAPHICS_SECTION_USER,   /* the user's GLideN64.custom.ini */
	VRAGENT_GRAPHICS_SECTION_SHARED  /* the shared one (GLideN64's per-game fixes) */
};

typedef struct {
	uint32_t size;               /* sizeof(vragent_graphics_info), set by the caller */
	int32_t per_game;            /* "Use per-game settings" (generalEmulation/enableCustomSettings) */
	int32_t game_section;        /* VRAGENT_GRAPHICS_SECTION_* */
	char game[64];               /* the section's name: the ROM's, as GLideN64 makes it */
	uint32_t max_msaa;           /* the GPU's limits */
	uint32_t max_anisotropy;
	uint32_t pending;            /* keys changed and not applied yet */
	uint32_t restarts;           /* GLideN64 restarts for changes in this session */
	uint32_t last_restart_ms;    /* the last one's time */
} vragent_graphics_info;

typedef struct {
	char key[64];                /* as in GLideN64.ini: "frameBufferEmulation/nativeResFactor" */
	int32_t is_float;            /* else a whole number */
	float value;                 /* in use (with what VR forces), or the change waiting to be applied */
	float global;                /* all games' (GLideN64.ini, else GLideN64's default) */
	float game;                  /* this game's section's, when has_game */
	int32_t has_game;            /* this game's section sets it (and per_game is on) */
	float min, max;
} vragent_graphics_setting;

/* The settings info and up to `max` of the keys. Returns how many keys there are. */
typedef int (*ptr_VRAgent_GetGraphics)(vragent_graphics_info *info, vragent_graphics_setting *settings, uint32_t max);
/* VRAgent_SetGraphics: saved for all games and not applied, as this game's section sets the key (its
 * value stays in use in this game, as with GLideN64's settings window) */
#define VRAGENT_GRAPHICS_SAVED_ONLY 1

/* Changes a key (VRAGENT_GRAPHICS_* target). Returns 0, VRAGENT_GRAPHICS_SAVED_ONLY, or
 * VRAGENT_ERROR_STATE: no game; VRAGENT_ERROR_IO: the file could not be written (the log says why), the
 * change applied all the same unless this game's value wins. */
typedef int (*ptr_VRAgent_SetGraphics)(const char *key, float value, int target);

#endif /* VR_AGENT_API_H */
