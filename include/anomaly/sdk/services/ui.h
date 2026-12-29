/* AUTO-GENERATED from ABCFramework/sdk/templates/services/ui.h.in - DO NOT EDIT DIRECTLY */
#pragma once
#include "anomaly/sdk/base.h"

#define ANOMALY_UI_SERVICE_V1_ID "anomaly.ui"
#define ANOMALY_UI_SERVICE_V1_VERSION 1u
#define ANOMALY_RGBA_V1(red, green, blue, alpha) \
    ((uint32_t)(red) | ((uint32_t)(green) << 8u) | \
     ((uint32_t)(blue) << 16u) | ((uint32_t)(alpha) << 24u))

#ifdef __cplusplus
extern "C" {
#endif

typedef enum AnomalyEspBoxFlagsV1 {
    ANOMALY_ESP_BOX_V1_NONE = 0,
    ANOMALY_ESP_BOX_V1_OUTLINE = 1u << 0u
} AnomalyEspBoxFlagsV1;

typedef struct AnomalyEspCameraV1 {
    uint32_t struct_size;
    uint32_t flags;
    double position[3];
    double rotation[3];
    float horizontal_fov_degrees;
    uint32_t reserved;
} AnomalyEspCameraV1;

typedef struct AnomalyEspEntityBoundsV1 {
    uint32_t struct_size;
    uint32_t flags;
    double center[3];
    double extent[3];
} AnomalyEspEntityBoundsV1;

typedef struct AnomalyEspBoxStyleV1 {
    uint32_t struct_size;
    uint32_t flags;
    uint32_t color_rgba;
    uint32_t outline_color_rgba;
    float thickness;
    float outline_thickness;
} AnomalyEspBoxStyleV1;

typedef enum AnomalyUiScreenPrimitiveKindV1 {
    ANOMALY_UI_SCREEN_PRIMITIVE_V1_LINE = 1,
    ANOMALY_UI_SCREEN_PRIMITIVE_V1_FILLED_RECT = 2,
    ANOMALY_UI_SCREEN_PRIMITIVE_V1_OUTLINE_RECT = 3,
    ANOMALY_UI_SCREEN_PRIMITIVE_V1_FILLED_CIRCLE = 4,
    ANOMALY_UI_SCREEN_PRIMITIVE_V1_OUTLINE_CIRCLE = 5
} AnomalyUiScreenPrimitiveKindV1;

// Batched screen-space game-overlay primitive. It is drawn behind host plugin
// windows, matching the old AHUD overlay ordering. For LINE, x/y and
// width/height are the two endpoints. For RECT, x/y is the top-left and
// width/height is the size. For CIRCLE, x/y is the centre and width is the
// radius. thickness applies to lines and outlined shapes.
typedef struct AnomalyUiScreenPrimitiveV1 {
    uint32_t struct_size;
    uint32_t kind;
    uint32_t color_rgba;
    float x;
    float y;
    float width;
    float height;
    float thickness;
} AnomalyUiScreenPrimitiveV1;

typedef enum AnomalyUiFrameStateV1 {
    ANOMALY_UI_FRAME_V1_NONE = 0,
    ANOMALY_UI_FRAME_V1_ITEM_HOVERED = 1u << 0u,
    ANOMALY_UI_FRAME_V1_WINDOW_FOCUSED = 1u << 1u,
    ANOMALY_UI_FRAME_V1_ITEM_ACTIVE = 1u << 2u,
    ANOMALY_UI_FRAME_V1_WANT_CAPTURE_MOUSE = 1u << 3u,
    ANOMALY_UI_FRAME_V1_WANT_CAPTURE_KEYBOARD = 1u << 4u,
    ANOMALY_UI_FRAME_V1_WANT_TEXT_INPUT = 1u << 5u
} AnomalyUiFrameStateV1;

#if 1
// Current child/table content area and scaled widget geometry, valid during on_draw.
typedef struct AnomalyUiLayoutMetricsV1 {
    uint32_t struct_size;
    uint32_t reserved;
    float available_width;
    float available_height;
    float cursor_x;
    float font_size;
    float frame_height;
    float item_spacing_x;
    float item_spacing_y;
    float frame_padding_x;
    float cell_padding_x;
    float cell_padding_y;
    float tab_bar_trailing_height;
} AnomalyUiLayoutMetricsV1;
#endif

typedef enum AnomalyUiTextInputFlagsV1 {
    ANOMALY_UI_TEXT_INPUT_V1_NONE = 0,
    ANOMALY_UI_TEXT_INPUT_V1_DIGITS = 1u << 0u,
    // Mask secret fields without changing the contents of the input buffer.
    ANOMALY_UI_TEXT_INPUT_V1_PASSWORD = 1u << 1u
} AnomalyUiTextInputFlagsV1;

typedef enum AnomalyUiTableFlagsV1 {
    ANOMALY_UI_TABLE_V1_NONE = 0,
    ANOMALY_UI_TABLE_V1_SIZING_FIXED_FIT = 1u << 0u,
    ANOMALY_UI_TABLE_V1_SIZING_STRETCH_PROP = 1u << 1u
} AnomalyUiTableFlagsV1;

// Child flags retain the native flag values accepted by begin_child.
typedef enum AnomalyUiChildFlagsV1 {
    ANOMALY_UI_CHILD_V1_NONE = 0,
    ANOMALY_UI_CHILD_V1_AUTO_RESIZE_Y = 1u << 5u
} AnomalyUiChildFlagsV1;

typedef enum AnomalyUiTabBarFlagsV1 {
    ANOMALY_UI_TAB_BAR_V1_NONE = 0,
    ANOMALY_UI_TAB_BAR_V1_REORDERABLE = 1u << 0u,
    ANOMALY_UI_TAB_BAR_V1_AUTO_SELECT_NEW_TABS = 1u << 1u,
    ANOMALY_UI_TAB_BAR_V1_NO_TAB_LIST_SCROLLING_BUTTONS = 1u << 2u,
    ANOMALY_UI_TAB_BAR_V1_NO_TOOLTIP = 1u << 3u,
    ANOMALY_UI_TAB_BAR_V1_FITTING_POLICY_RESIZE_DOWN = 1u << 4u,
    ANOMALY_UI_TAB_BAR_V1_FITTING_POLICY_SCROLL = 1u << 5u
} AnomalyUiTabBarFlagsV1;

typedef enum AnomalyUiTabItemFlagsV1 {
    ANOMALY_UI_TAB_ITEM_V1_NONE = 0,
    ANOMALY_UI_TAB_ITEM_V1_UNSAVED_DOCUMENT = 1u << 0u,
    ANOMALY_UI_TAB_ITEM_V1_SET_SELECTED = 1u << 1u,
    ANOMALY_UI_TAB_ITEM_V1_NO_CLOSE_WITH_MIDDLE_MOUSE_BUTTON = 1u << 2u,
    ANOMALY_UI_TAB_ITEM_V1_NO_PUSH_ID = 1u << 3u,
    ANOMALY_UI_TAB_ITEM_V1_NO_TOOLTIP = 1u << 4u
} AnomalyUiTabItemFlagsV1;

typedef enum AnomalyUiGlassVariantV1 {
    // Floating panels, toasts and menus: blurred, lightly tinted, refracting rim.
    ANOMALY_UI_GLASS_V1_REGULAR = 0,
    // Highly translucent and sharp.
    ANOMALY_UI_GLASS_V1_CLEAR = 1,
    // Thick frosted material without a lens.
    ANOMALY_UI_GLASS_V1_MATERIAL = 2,
    // Unblurred magnifying droplet for a selection; draw it before the label it carries.
    ANOMALY_UI_GLASS_V1_THUMB = 3
} AnomalyUiGlassVariantV1;

typedef enum AnomalyUiGlassFlagsV1 {
    ANOMALY_UI_GLASS_V1_NONE = 0,
    ANOMALY_UI_GLASS_V1_NO_SHADOW = 1u << 0u,
    // Drops the specular rim line and the contact hairline, leaving an edge drawn by
    // refraction and shading alone.
    ANOMALY_UI_GLASS_V1_NO_RIM = 1u << 1u
} AnomalyUiGlassFlagsV1;

// struct_size must be set. A tint_rgba alpha of zero keeps the variant's own tint.
// Fields past `scale` are optional and read only when struct_size covers them.
typedef struct AnomalyUiGlassStyleV1 {
    uint32_t struct_size;
    uint32_t flags;      // AnomalyUiGlassFlagsV1
    uint32_t variant;    // AnomalyUiGlassVariantV1
    uint32_t tint_rgba;
    float rounding;
    float scale;         // <= 0 uses 1
    float opacity;       // 0..1 fades the whole surface; absent means 1
    float refraction_scale;  // multiplies how far the edge bends the backdrop; <= 0 or absent means 1
} AnomalyUiGlassStyleV1;

// Stable C facade over the host UI implementation. Plugins never exchange C++ UI types.
// Window and widget calls are valid only during on_draw. draw_screen_primitives
// is also valid during on_overlay.
typedef struct AnomalyUiServiceV1 {
    uint32_t struct_size;
    uint32_t service_version;
    void* user;
    void (ANOMALY_CALL *set_next_window_size)(
        void* user, float width, float height, uint32_t condition);
    int (ANOMALY_CALL *begin_window)(
        void* user, AnomalyStringViewV1 title, int* open, uint32_t flags);
    void (ANOMALY_CALL *end_window)(void* user);
    void (ANOMALY_CALL *text)(void* user, AnomalyStringViewV1 text);
    int (ANOMALY_CALL *button)(
        void* user, AnomalyStringViewV1 label, float width, float height);
    int (ANOMALY_CALL *draw_entity_bbox)(
        void* user, const AnomalyEspCameraV1* camera,
        const AnomalyEspEntityBoundsV1* bounds, const AnomalyEspBoxStyleV1* style);
    int (ANOMALY_CALL *checkbox)(void* user, AnomalyStringViewV1 label, int* value);
    int (ANOMALY_CALL *slider_float)(
        void* user, AnomalyStringViewV1 label, float* value,
        float minimum, float maximum);
    int (ANOMALY_CALL *color_edit4)(
        void* user, AnomalyStringViewV1 label, float rgba[4]);
    int (ANOMALY_CALL *draw_entity_box3d)(
        void* user, const AnomalyEspCameraV1* camera,
        const AnomalyEspEntityBoundsV1* bounds, const AnomalyEspBoxStyleV1* style);
    int (ANOMALY_CALL *draw_entity_label)(
        void* user, const AnomalyEspCameraV1* camera,
        const AnomalyEspEntityBoundsV1* bounds, AnomalyStringViewV1 text,
        uint32_t color_rgba);
    void (ANOMALY_CALL *separator)(void* user);
    int (ANOMALY_CALL *begin_child)(
        void* user, AnomalyStringViewV1 id,
        float width, float height, uint32_t flags);
    void (ANOMALY_CALL *end_child)(void* user);
    int (ANOMALY_CALL *begin_table)(
        void* user, AnomalyStringViewV1 id, int32_t columns,
        uint32_t flags, float outer_width, float outer_height);
    void (ANOMALY_CALL *table_next_row)(void* user);
    int (ANOMALY_CALL *table_next_column)(void* user);
    void (ANOMALY_CALL *end_table)(void* user);
    int (ANOMALY_CALL *begin_menu)(
        void* user, AnomalyStringViewV1 label, int enabled);
    void (ANOMALY_CALL *end_menu)(void* user);
    void (ANOMALY_CALL *open_popup)(void* user, AnomalyStringViewV1 id);
    int (ANOMALY_CALL *begin_popup_modal)(
        void* user, AnomalyStringViewV1 id, int* open, uint32_t flags);
    void (ANOMALY_CALL *end_popup)(void* user);
    void (ANOMALY_CALL *close_current_popup)(void* user);
    int (ANOMALY_CALL *filter_match)(
        void* user, AnomalyStringViewV1 filter, AnomalyStringViewV1 value);
    uint32_t (ANOMALY_CALL *frame_state)(void* user);
    void (ANOMALY_CALL *set_next_window_size_constraints)(
        void* user, float minimum_width, float minimum_height,
        float maximum_width, float maximum_height);
    void (ANOMALY_CALL *get_window_size)(void* user, float* width, float* height);
    int (ANOMALY_CALL *input_uint32)(
        void* user, AnomalyStringViewV1 label, uint32_t* value,
        uint32_t step, uint32_t step_fast);
    int (ANOMALY_CALL *input_double)(
        void* user, AnomalyStringViewV1 label, double* value,
        double step, double step_fast);
    // Valid during on_draw and on_update.
    int (ANOMALY_CALL *developer_mode_enabled)(void* user);
    // The buffer is plugin-owned, must have capacity for a trailing null, and is
    // accessed only during the current on_draw callback.
    int (ANOMALY_CALL *input_text)(
        void* user, AnomalyStringViewV1 label, char* buffer,
        size_t buffer_capacity, uint32_t flags);
    int (ANOMALY_CALL *button_enabled)(
        void* user, AnomalyStringViewV1 label,
        float width, float height, int enabled);
    void (ANOMALY_CALL *same_line)(
        void* user, float offset_from_start_x, float spacing);
    void (ANOMALY_CALL *set_cursor_pos_x)(void* user, float local_x);
    // Displays a text link and queues a host-owned browser launch when it is
    // left-clicked. The URL must use the http:// or https:// scheme.
    int (ANOMALY_CALL *text_link)(
        void* user, AnomalyStringViewV1 label, AnomalyStringViewV1 url);
    // Tab containers are scoped like begin_table/begin_menu. The matching
    // end function is required only when the begin function returns non-zero.
    int (ANOMALY_CALL *begin_tab_bar)(
        void* user, AnomalyStringViewV1 id, uint32_t flags);
    int (ANOMALY_CALL *begin_tab_item)(
        void* user, AnomalyStringViewV1 label, int* open,
        uint32_t flags, int enabled);
    void (ANOMALY_CALL *end_tab_item)(void* user);
    void (ANOMALY_CALL *end_tab_bar)(void* user);
    // Uses the current Anomaly UI font and wraps text against the available content width.
    void (ANOMALY_CALL *text_wrapped)(void* user, AnomalyStringViewV1 text);
    // Fits the child height to its content, capped by the remaining parent area (or max_height).
    // A max_height of zero uses the parent's available content height.
    int (ANOMALY_CALL *begin_child_auto_fit_y)(
        void* user, AnomalyStringViewV1 id, float width, float max_height);
    // Optional append-only API: renders the same slider but disables interaction when enabled == 0.
    int (ANOMALY_CALL *slider_float_enabled)(
        void* user, AnomalyStringViewV1 label, float* value,
        float minimum, float maximum, int enabled);
    // Width for the next input/slider only; negative values reserve space at the right edge.
    // A width of -1 fills the remaining content width, leaving one pixel.
    void (ANOMALY_CALL *set_next_item_width)(void* user, float width);
    // Optional append-only overlay API. Overlay calls draw on the foreground of the main
    // viewport, above every window, in viewport pixels with the origin at its top left.
    // They are valid only during on_draw and need no window. Angles are radians, 0 points
    // right and positive angles turn clockwise (screen Y grows downward).
    void (ANOMALY_CALL *overlay_viewport_size)(void* user, float* width, float* height);
    // Draws the host liquid glass material and returns 1, or draws the host's solid fallback
    // and returns 0 when the glass renderer is unavailable or Reduce Transparency is on.
    // A rounding of half the shorter side makes a disc or capsule.
    int (ANOMALY_CALL *overlay_glass)(
        void* user, float x, float y, float width, float height,
        const AnomalyUiGlassStyleV1* style);
    void (ANOMALY_CALL *overlay_rect_filled)(
        void* user, float x, float y, float width, float height,
        uint32_t color_rgba, float rounding);
    void (ANOMALY_CALL *overlay_line)(
        void* user, float x0, float y0, float x1, float y1,
        uint32_t color_rgba, float thickness);
    void (ANOMALY_CALL *overlay_circle)(
        void* user, float center_x, float center_y, float radius,
        uint32_t color_rgba, float thickness);
    // Fills the band between inner_radius and outer_radius from angle_start to angle_end.
    void (ANOMALY_CALL *overlay_ring_sector)(
        void* user, float center_x, float center_y, float inner_radius, float outer_radius,
        float angle_start, float angle_end, uint32_t color_rgba);
    // A font_size of zero uses the current Anomaly UI font size.
    void (ANOMALY_CALL *overlay_measure_text)(
        void* user, AnomalyStringViewV1 text, float font_size, float* width, float* height);
    void (ANOMALY_CALL *overlay_text)(
        void* user, float x, float y, AnomalyStringViewV1 text,
        uint32_t color_rgba, float font_size);
    // Liquid glass shaped as a ring sector; returns like overlay_glass. The span
    // angle_end - angle_start must be greater than 0 and less than pi. style->rounding
    // rounds the four corners and is capped at half the band thickness.
    int (ANOMALY_CALL *overlay_glass_ring_sector)(
        void* user, float center_x, float center_y, float inner_radius, float outer_radius,
        float angle_start, float angle_end, const AnomalyUiGlassStyleV1* style);
    // Appends a batch below host plugin windows. Valid during plugin rendering callbacks.
    int (ANOMALY_CALL *draw_screen_primitives)(
        void* user, const AnomalyUiScreenPrimitiveV1* primitives,
        size_t count);
    // Optional on_draw widget. Draws a square check box and returns 1 when value changes.
    int (ANOMALY_CALL *checkbox_square)(void* user, AnomalyStringViewV1 label, int* value);
    // Optional on_draw button. Selection uses the host accent and contrasting
    // text; labels wrap within the resolved width. Zero height fits the label.
    int (ANOMALY_CALL *button_selected)(
        void* user, AnomalyStringViewV1 label, float width, float height,
        int selected, int enabled);
#if 1
    // Optional append-only. Returns zero for an undersized output structure.
    int (ANOMALY_CALL *get_layout_metrics)(void* user, AnomalyUiLayoutMetricsV1* metrics);
    // Text on the same background layer as draw_screen_primitives, below plugin windows.
    void (ANOMALY_CALL *draw_screen_text)(
        void* user, float x, float y, AnomalyStringViewV1 text,
        uint32_t color_rgba, float font_size);
#endif
#if 1
    // Optional on_draw opt-in for a non-interactive item (e.g. a texture).
    // Claims its rectangle without drawing or advancing layout. The caller
    // supplies a stable ID unique in the current window. Returns 1 on press.
    int (ANOMALY_CALL *button_over_last_item)(void* user, AnomalyStringViewV1 id);
#endif
#if 0
    int (ANOMALY_CALL *combo)(
        void* user, AnomalyStringViewV1 label,
        const AnomalyStringViewV1* items, size_t item_count, size_t* selected_index);
#endif
#if 0
    // Optional on_draw extensions for the last visible item. Pointer
    // coordinates and primitives are relative to the item's top left.
    int (ANOMALY_CALL *item_hover_fraction)(void* user, float* fraction);
    int (ANOMALY_CALL *draw_item_primitives)(
        void* user, const AnomalyUiScreenPrimitiveV1* primitives, size_t count);
    int (ANOMALY_CALL *item_pointer)(void* user, float* x, float* y, int32_t* pressed);
#endif
} AnomalyUiServiceV1;

#ifdef __cplusplus
}
#endif
