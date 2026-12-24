#pragma once
#include "model.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace creative_mode {

struct FolderCrumb {
    std::string name;
    std::string path;
};

inline std::vector<FolderCrumb> FolderBreadcrumbs(std::string_view folder) {
    std::vector<FolderCrumb> result;
    if (!FolderPath(folder)) return result;
    std::size_t pos = 1; // skip leading '/'
    while (pos < folder.size()) {
        const auto slash = folder.find('/', pos);
        if (slash == std::string_view::npos) break;
        result.push_back({std::string(folder.substr(pos, slash - pos)), std::string(folder.substr(0, slash + 1))});
        pos = slash + 1;
    }
    return result;
}

inline std::string FolderShortLabel(std::string_view folder) {
    const auto crumbs = FolderBreadcrumbs(folder);
    if (crumbs.empty()) return {};
    if (crumbs.size() == 1) return crumbs.back().name;
    if (crumbs.size() == 2) return crumbs[0].name + "/" + crumbs[1].name;
    return crumbs[crumbs.size() - 2].name + "/" + crumbs.back().name;
}

inline void ExpandFolderAncestors(std::unordered_set<std::string>& expanded, std::string_view folder) {
    const auto crumbs = FolderBreadcrumbs(folder);
    for (std::size_t i = 0; i + 1 < crumbs.size(); ++i) {
        expanded.insert(crumbs[i].path);
    }
}

struct FolderTreeRow {
    std::string path;
    std::string prefix;
    std::string label;
    std::size_t count{};
    int depth{};
    bool has_children{};
    bool expanded{};
    bool Matches(std::string_view folder) const {
        if (folder.empty()) return false;
        return folder == path || (!prefix.empty() && folder.starts_with(prefix) && path.starts_with(folder));
    }
};

class FolderTree {
public:
    struct Node {
        std::string path;
        std::string lower_path;
        std::string name;
        std::size_t parent{};
        std::size_t count{};
        std::vector<std::size_t> children;
    };

    void Clear() {
        nodes_.clear();
        by_path_.clear();
        total_ = 0;
    }

    template<class Iter, class GetPath>
    void Build(Iter begin, Iter end, GetPath get_path, bool sort_by_count) {
        BuildFiltered(begin, end, get_path, [](const auto&) { return true; }, sort_by_count);
    }

    template<class Iter, class GetPath, class Pred>
    void BuildFiltered(Iter begin, Iter end, GetPath get_path, Pred&& pred, bool sort_by_count) {
        Clear();
        nodes_.push_back(Node{{}, {}, {}, 0, 0, {}});
        by_path_.emplace(std::string{}, std::size_t{0});
        std::string_view last_folder;
        std::size_t last_leaf = 0;
        std::size_t run_count = 0;
        const auto flush_run = [&] {
            if (!run_count) return;
            total_ += run_count;
            std::size_t cur = last_leaf;
            while (true) {
                nodes_[cur].count += run_count;
                if (cur == 0) break;
                cur = nodes_[cur].parent;
            }
            run_count = 0;
        };
        for (auto it = begin; it != end; ++it) {
            if (!pred(*it)) continue;
            const std::string_view asset_path = get_path(*it);
            const auto slash = asset_path.rfind('/');
            if (slash == std::string_view::npos || slash == 0) continue;
            const std::string_view folder = asset_path.substr(0, slash + 1);
            // Sorted catalogs place consecutive assets in the same folder;
            // coalesce them into one ancestor count increment.
            if (folder == last_folder && last_leaf != 0) {
                ++run_count;
                continue;
            }
            if (!FolderPath(folder)) continue;
            flush_run();
            std::size_t leaf{};
            if (const auto cached = by_path_.find(folder); cached != by_path_.end()) {
                leaf = cached->second;
            } else {
                std::size_t parent = 0;
                std::size_t pos = 1;
                while (pos < folder.size()) {
                    const auto next = folder.find('/', pos);
                    if (next == std::string_view::npos) break;
                    const std::string_view seg_path = folder.substr(0, next + 1);
                    const std::string_view seg_name = folder.substr(pos, next - pos);
                    std::size_t idx{};
                    if (const auto found = by_path_.find(seg_path); found != by_path_.end()) {
                        idx = found->second;
                    } else {
                        idx = nodes_.size();
                        nodes_.push_back(Node{std::string(seg_path), LowerAscii(seg_path), std::string(seg_name), parent, 0, {}});
                        by_path_.emplace(nodes_[idx].path, idx);
                        nodes_[parent].children.push_back(idx);
                    }
                    parent = idx;
                    pos = next + 1;
                }
                leaf = parent;
            }
            last_folder = nodes_[leaf].path;
            last_leaf = leaf;
            run_count = 1;
        }
        flush_run();
        SortAll(sort_by_count);
    }

    std::size_t Total() const { return total_; }

    std::size_t CountOf(std::string_view folder) const {
        if (folder.empty()) return total_;
        const auto found = by_path_.find(folder);
        return found == by_path_.end() ? 0 : nodes_[found->second].count;
    }

    std::vector<FolderTreeRow> Flatten(const std::unordered_set<std::string>& expanded, std::string_view query = {}) const {
        std::vector<FolderTreeRow> rows;
        if (nodes_.empty()) return rows;
        if (!query.empty()) {
            const auto needle = LowerAscii(query);
            std::vector<std::size_t> matched;
            for (std::size_t i = 1; i < nodes_.size(); ++i) {
                if (nodes_[i].lower_path.find(needle) != std::string::npos) matched.push_back(i);
            }
            // Prefer deeper/more specific matches sorted by count desc then path.
            std::sort(matched.begin(), matched.end(), [&](std::size_t a, std::size_t b) {
                if (nodes_[a].count != nodes_[b].count) return nodes_[a].count > nodes_[b].count;
                return CaseLess(nodes_[a].path, nodes_[b].path);
            });
            if (matched.size() > 120) matched.resize(120);
            rows.reserve(matched.size());
            for (const auto idx : matched) {
                std::string rel = nodes_[idx].path;
                if (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
                if (!rel.empty() && rel.back() == '/') rel.pop_back();
                rows.push_back({nodes_[idx].path, nodes_[idx].path, std::move(rel), nodes_[idx].count, 0, !nodes_[idx].children.empty(), false});
            }
            return rows;
        }
        for (const auto child : nodes_[0].children) {
            AppendBranch(child, 0, expanded, rows);
        }
        return rows;
    }

private:
    struct TransparentHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view s) const noexcept { return std::hash<std::string_view>{}(s); }
    };
    struct TransparentEqual {
        using is_transparent = void;
        bool operator()(std::string_view a, std::string_view b) const noexcept { return a == b; }
    };

    static std::string LowerAscii(std::string_view value) {
        std::string out(value.size(), '\0');
        for (std::size_t i = 0; i < value.size(); ++i) {
            out[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(value[i])));
        }
        return out;
    }

    static bool CaseLess(std::string_view a, std::string_view b) {
        const auto n = std::min(a.size(), b.size());
        for (std::size_t i = 0; i < n; ++i) {
            const auto ca = std::tolower(static_cast<unsigned char>(a[i]));
            const auto cb = std::tolower(static_cast<unsigned char>(b[i]));
            if (ca != cb) return ca < cb;
        }
        return a.size() < b.size();
    }

    void SortAll(bool sort_by_count) {
        for (auto& node : nodes_) {
            std::sort(node.children.begin(), node.children.end(), [&](std::size_t a, std::size_t b) {
                if (sort_by_count && nodes_[a].count != nodes_[b].count) return nodes_[a].count > nodes_[b].count;
                return CaseLess(nodes_[a].name, nodes_[b].name);
            });
        }
    }

    void AppendBranch(std::size_t idx, int depth, const std::unordered_set<std::string>& expanded, std::vector<FolderTreeRow>& out) const {
        const std::string& start_path = nodes_[idx].path;
        std::size_t cur = idx;
        std::string label = nodes_[cur].name;
        // Collapse pure pass-through single-child folders (no direct assets and no siblings).
        while (nodes_[cur].children.size() == 1) {
            const std::size_t only = nodes_[cur].children.front();
            if (nodes_[only].count != nodes_[cur].count) break;
            cur = only;
            label += '/';
            label += nodes_[cur].name;
        }
        const bool has_children = !nodes_[cur].children.empty();
        const bool is_expanded = has_children && expanded.contains(nodes_[cur].path);
        out.push_back({nodes_[cur].path, start_path, std::move(label), nodes_[cur].count, depth, has_children, is_expanded});
        if (is_expanded) {
            for (const auto child : nodes_[cur].children) {
                AppendBranch(child, depth + 1, expanded, out);
            }
        }
    }

    std::vector<Node> nodes_;
    std::unordered_map<std::string, std::size_t, TransparentHash, TransparentEqual> by_path_;
    std::size_t total_{};
};

}
