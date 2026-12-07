#pragma once
#include <anomaly/sdk/cpp.hpp>
#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>

namespace creative_mode {
inline AnomalyUiLayoutMetricsV1 Layout(const AnomalyUiServiceV1& ui) {
    AnomalyUiLayoutMetricsV1 metrics{sizeof(metrics)};
    ui.get_layout_metrics(ui.user,&metrics);
    return metrics;
}
inline std::string FitLabel(const AnomalyUiServiceV1& ui,std::string_view label,float width) {
    float measured{},height{};
    ui.overlay_measure_text(ui.user,anomaly::sdk::StringView(label),0,&measured,&height);
    if (measured <= width) return std::string(label);
    auto end = label.size();
    while (end) {
        --end;
        while (end && (static_cast<unsigned char>(label[end])&0xc0) == 0x80) --end;
        const auto candidate = std::string(label.substr(0,end))+"...";
        ui.overlay_measure_text(ui.user,anomaly::sdk::StringView(candidate),0,&measured,&height);
        if (measured <= width) return candidate;
    }
    return "...";
}
struct ChildPanel {
    const AnomalyUiServiceV1& ui; bool visible;
    ChildPanel(const AnomalyUiServiceV1& ui,const char* id,float width,float height)
        : ui(ui),visible(ui.begin_child(ui.user,anomaly::sdk::StringView(id),width,height,0) != 0) {}
    ~ChildPanel() { ui.end_child(ui.user); }
};
struct TablePanel {
    const AnomalyUiServiceV1& ui; bool visible;
    TablePanel(const AnomalyUiServiceV1& ui,const char* id,int columns,std::uint32_t flags = 0,float width = 0)
        : ui(ui),visible(ui.begin_table(ui.user,anomaly::sdk::StringView(id),columns,flags,width,0) != 0) {}
    ~TablePanel() { if (visible) ui.end_table(ui.user); }
};
struct PagePanel {
    const AnomalyUiServiceV1& ui; float width; bool visible;
    PagePanel(const AnomalyUiServiceV1& ui,const char* id,float maximum) : ui(ui) {
        const auto metrics = Layout(ui);
        width = std::min(maximum,metrics.available_width);
        ui.set_cursor_pos_x(ui.user,metrics.cursor_x+(metrics.available_width-width)/2);
        visible = ui.begin_child(ui.user,anomaly::sdk::StringView(id),width,-metrics.item_spacing_y-std::ceil(metrics.tab_bar_trailing_height),0) != 0;
    }
    ~PagePanel() { ui.end_child(ui.user); }
};
}
