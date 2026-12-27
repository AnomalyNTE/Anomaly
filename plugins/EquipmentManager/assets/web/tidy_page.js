// Tidy page: filter equipment and apply batch lock/discard states through the
// existing queued command path. All labels come from host localization.

import { equipmentIcon } from "./asset_images.js";

const SHAPE_GROUP_NUMBER = {
  H_2: 2, V_2: 2,
  H_3: 3, V_3: 3, L_3_TL: 3, L_3_TR: 3, L_3_BL: 3, L_3_BR: 3,
  H_4: 4, V_4: 4, Trap_4_H: 4, Trap_4_V: 4,
};
const SHAPE_ORDER = ["H_2", "V_2", "H_3", "V_3", "L_3_TL", "L_3_TR", "L_3_BL", "L_3_BR", "H_4", "V_4", "Trap_4_H", "Trap_4_V"];
const QUALITY_ORDER = ["White", "Green", "Blue", "Purple", "Gold", "Red"];
const MAIN_ORDER = [
  "AtkAdd", "AtkUp", "HPMaxAdd", "HPMaxUp", "DefUp", "CritBase", "CritDamageBase",
  "MagBase", "UnbalIntensityBase", "HealUp", "ChargeGetEfficiencyBase",
  "DamageUpGeneralBase", "DamageUpCosmosBase", "DamageUpNatureBase", "DamageUpIncantationBase",
  "DamageUpChaosBase", "DamageUpPsycheBase", "DamageUpLakshanaBase", "DamageUpPsychicallyBase",
];
const SUB_ORDER = [
  "AtkAdd", "AtkUp", "HPMaxAdd", "HPMaxUp", "DefAdd", "DefUp", "CritBase", "CritDamageBase",
  "MagBase", "UnbalIntensityBase", "DamageUpGeneralBase",
];
const MAX_OPERATIONS = 512;
const MAX_CARDS = 200;
const MAX_PLANS = 128;

const emptyFilters = () => ({ type: "all", shapes: [], qualities: [], main: "", suit: "", include: [], exclude: [] });
const cloneFilters = (value) => ({
  type: value.type, shapes: [...value.shapes], qualities: [...value.qualities],
  main: value.main, suit: value.suit, include: [...value.include], exclude: [...value.exclude],
});
const uidKey = (uid) => uid == null ? "" : `${uid.slot}:${uid.serial}`;

export function createTidyPage({ mount, api, t, node, inventory, canRun, refreshInventory, trackOperation, readPreference, savePreference }) {
  const state = {
    filters: emptyFilters(), plans: [], activeTab: "pending", rightTab: "filter", activePlanType: "discard",
    selected: { discard: new Set(), lock: new Set() }, protectEquipped: true, busy: false,
    message: "", messageError: false, pendingDeleteId: null, loaded: false, selectedKey: "",
    checked: new Set(), pageKeys: [], listCount: 0,
  };
  let planSequence = 0;

  const page = mount.closest("section") || mount;
  const stringList = (value) => Array.isArray(value) ? value.filter((entry) => typeof entry === "string") : [];
  const sanitizeFilters = (value) => {
    const next = emptyFilters();
    if (!value || typeof value !== "object" || Array.isArray(value)) return next;
    next.type = ["all", "module", "core"].includes(value.type) ? value.type : "all";
    next.shapes = stringList(value.shapes);
    next.qualities = stringList(value.qualities);
    next.main = typeof value.main === "string" ? value.main : "";
    next.suit = typeof value.suit === "string" ? value.suit : "";
    next.include = stringList(value.include);
    next.exclude = stringList(value.exclude);
    return next;
  };
  function ensureLoaded() {
    if (state.loaded) return;
    state.loaded = true;
    try {
      const saved = JSON.parse(readPreference() || "null");
      if (!saved || typeof saved !== "object" || Array.isArray(saved)) return;
      if (saved.filters) state.filters = sanitizeFilters(saved.filters);
      if (Array.isArray(saved.plans)) {
        state.plans = saved.plans.filter((plan) => plan && typeof plan.id === "string" && typeof plan.name === "string" &&
          (plan.type === "discard" || plan.type === "lock") && plan.filters && typeof plan.filters === "object")
          .slice(0, MAX_PLANS).map((plan) => ({
            id: plan.id, type: plan.type, name: plan.name.slice(0, 32), filters: sanitizeFilters(plan.filters),
          }));
      }
    } catch { /* invalid saved preferences fall back to defaults */ }
  }
  function persistPrefs() {
    savePreference(JSON.stringify({ filters: state.filters, plans: state.plans }));
  }

  // ---- localization helpers -------------------------------------------------
  const statLabel = (id, fallback) => {
    const key = `web.preference_stat_${String(id || "").toLowerCase()}`;
    const label = t(key);
    return label !== key ? label : (fallback || id || "");
  };
  const shapeLabel = (id) => {
    const key = `web.organize_shape_${String(id || "").toLowerCase()}`;
    const label = t(key);
    return label !== key ? label : (id || "");
  };
  const shapeGroupLabel = (group) => {
    const key = `web.organize_shape_group_${group}`;
    const label = t(key);
    return label !== key ? label : t("web.organize_shape_group_other");
  };
  const qualityLabel = (quality) => {
    const key = `web.organize_quality_${String(quality || "").toLowerCase()}`;
    const label = t(key);
    if (label !== key) return label;
    return t(`web.quality_${String(quality || "").toLowerCase()}`);
  };
  const typeLabel = (type) => type === "module" ? t("web.module") : type === "core" ? t("web.core") : t("web.organize_type_all");
  const planTypeLabel = (type) => t(type === "discard" ? "web.organize_plan_discard" : "web.organize_plan_lock");

  // ---- data helpers ---------------------------------------------------------
  const allItems = () => Array.isArray(inventory()?.items) ? inventory().items : [];
  const mainStatsOf = (item) => item.kind === "core"
    ? (item.main_stat ? [item.main_stat] : (item.main_stats || []))
    : (item.main_stats || []);
  const inTab = (item, tab) => tab === "pending" ? (!item.locked && !item.discarded)
    : tab === "locked" ? (item.locked && !item.discarded) : Boolean(item.discarded);

  function matchesFilters(item, filter) {
    if (filter.type !== "all" && item.kind !== filter.type) return false;
    if (filter.shapes.length && (item.kind !== "module" || !filter.shapes.includes(item.shape_id))) return false;
    if (filter.qualities.length && !filter.qualities.includes(item.quality)) return false;
    if (filter.main && !mainStatsOf(item).some((stat) => stat && stat.id === filter.main)) return false;
    if (filter.suit && (item.kind !== "core" || item.suit_name !== filter.suit)) return false;
    const owned = (item.sub_stats || []).map((stat) => stat && stat.id).filter(Boolean);
    if (filter.include.length && !filter.include.every((id) => owned.includes(id))) return false;
    if (filter.exclude.length && filter.exclude.some((id) => owned.includes(id))) return false;
    return true;
  }

  function catalog(items) {
    const shapes = new Map(), qualities = new Set(), mainIds = new Set(), subIds = new Map(), suits = new Set();
    for (const item of items) {
      if (item.kind === "module" && item.shape_id && Array.isArray(item.cells) && item.cells.length && !shapes.has(item.shape_id))
        shapes.set(item.shape_id, item.cells);
      if (item.quality) qualities.add(item.quality);
      for (const stat of mainStatsOf(item)) if (stat && stat.id && !mainIds.has(stat.id)) mainIds.add(stat.id);
      for (const stat of item.sub_stats || []) if (stat && stat.id && !subIds.has(stat.id)) subIds.set(stat.id, stat.name || "");
      if (item.kind === "core" && item.suit_name) suits.add(item.suit_name);
    }
    const shapeList = [...shapes.entries()].map(([id, cells]) => ({
      id, cells, group: SHAPE_GROUP_NUMBER[id] || (cells ? cells.length : 0),
    })).sort((left, right) => {
      const groupOrder = (left.group || 99) - (right.group || 99);
      if (groupOrder) return groupOrder;
      const li = SHAPE_ORDER.indexOf(left.id), ri = SHAPE_ORDER.indexOf(right.id);
      return (li < 0 ? 99 : li) - (ri < 0 ? 99 : ri) || left.id.localeCompare(right.id);
    });
    const mainSorted = [...mainIds].sort((left, right) => {
      const li = MAIN_ORDER.indexOf(left), ri = MAIN_ORDER.indexOf(right);
      return (li < 0 ? 99 : li) - (ri < 0 ? 99 : ri) || left.localeCompare(right);
    });
    const subSorted = [...subIds.keys()].sort((left, right) => {
      const li = SUB_ORDER.indexOf(left), ri = SUB_ORDER.indexOf(right);
      return (li < 0 ? 99 : li) - (ri < 0 ? 99 : ri) || left.localeCompare(right);
    });
    const language = document.documentElement.lang || undefined;
    return {
      shapes: shapeList,
      qualities: QUALITY_ORDER.filter((quality) => qualities.has(quality)),
      mains: mainSorted.map((id) => ({ id, label: statLabel(id) })),
      subs: subSorted.map((id) => ({ id, label: statLabel(id, subIds.get(id)) })),
      suits: [...suits].sort((left, right) => left.localeCompare(right, language)),
    };
  }

  function enabledPlans() {
    const set = state.selected[state.activePlanType];
    return state.plans.filter((plan) => plan.type === state.activePlanType && set.has(plan.id));
  }
  function currentMatched() {
    const items = allItems();
    if (state.rightTab === "plans") {
      const active = enabledPlans();
      if (!active.length) return [];
      return items.filter((item) => active.some((plan) => matchesFilters(item, plan.filters)));
    }
    return items.filter((item) => matchesFilters(item, state.filters));
  }

  function planSummary(filter) {
    const parts = [];
    if (filter.type !== "all") parts.push(typeLabel(filter.type));
    const qualityNames = filter.qualities.map(qualityLabel);
    if (qualityNames.length) parts.push(qualityNames.join("/"));
    const shapeNames = filter.shapes.map(shapeLabel);
    if (shapeNames.length) parts.push(t("web.organize_summary_shapes", shapeNames.join("/")));
    if (filter.main) parts.push(t("web.organize_summary_main", statLabel(filter.main)));
    if (filter.suit) parts.push(t("web.organize_summary_suit", filter.suit));
    const include = filter.include.map((id) => statLabel(id));
    if (include.length) parts.push(t("web.organize_summary_include", include.join("/")));
    const exclude = filter.exclude.map((id) => statLabel(id));
    if (exclude.length) parts.push(t("web.organize_summary_exclude", exclude.join("/")));
    return parts.length ? parts.join(" · ") : t("web.organize_no_filter");
  }

  // ---- DOM skeleton ---------------------------------------------------------
  const root = node("div", "org-root");
  const layout = node("div", "org-layout");

  const resultPanel = node("section", "org-panel org-results-panel");
  const resultsHead = node("div", "org-results-head");
  const tabsHost = node("div", "org-state-tabs"); tabsHost.setAttribute("role", "tablist");
  const resultCount = node("span", "org-result-count");
  const selectAllLabel = node("label", "org-select-all");
  const selectAllInput = node("input"); selectAllInput.type = "checkbox";
  selectAllLabel.append(selectAllInput, node("span", "", t("web.organize_select_all")));
  resultsHead.append(tabsHost, resultCount, selectAllLabel);
  const grid = node("div", "org-results-grid");
  const resultsFoot = node("footer", "org-results-foot");
  const footCount = node("span", "org-foot-count");
  const modeHint = node("span", "org-mode-hint");
  const protectLabel = node("label", "org-protect");
  const protectInput = node("input"); protectInput.type = "checkbox"; protectInput.checked = true;
  protectLabel.append(protectInput, node("span", "", t("web.organize_protect")));
  const statusText = node("span", "org-status"); statusText.setAttribute("role", "status"); statusText.hidden = true;
  const footActions = node("div", "org-foot-actions");
  const lockButton = node("button", "button org-action-lock", t("web.organize_lock")); lockButton.type = "button";
  const discardButton = node("button", "button org-action-discard", t("web.organize_discard")); discardButton.type = "button";
  footActions.append(lockButton, discardButton);
  resultsFoot.append(footCount, modeHint, protectLabel, statusText, footActions);
  const detailsPanel = node("section", "org-details");
  detailsPanel.hidden = true;
  const detailsHead = node("div", "org-details-head");
  const detailsIcon = node("span", "org-details-icon");
  const detailsCopy = node("div", "org-details-copy");
  const detailsKind = node("span", "org-details-kind");
  const detailsName = node("span", "org-details-name");
  const detailsChips = node("span", "org-details-chips");
  detailsCopy.append(detailsKind, detailsName, detailsChips);
  const detailsClose = node("button", "icon-button org-details-close", "×"); detailsClose.type = "button";
  detailsClose.setAttribute("aria-label", t("web.organize_close_details"));
  detailsHead.append(detailsIcon, detailsCopy, detailsClose);
  const detailsAttrs = node("div", "attributes org-details-attrs");
  const detailsActions = node("div", "org-details-actions");
  const detailLockButton = node("button", "button quiet org-detail-lock"); detailLockButton.type = "button";
  const detailDiscardButton = node("button", "button quiet org-detail-discard"); detailDiscardButton.type = "button";
  detailsActions.append(detailLockButton, detailDiscardButton);
  detailsPanel.append(detailsHead, detailsAttrs, detailsActions);
  detailsClose.onclick = () => { state.selectedKey = ""; syncSelection(); };
  resultPanel.append(resultsHead, grid, resultsFoot);
  page.append(detailsPanel);
  protectInput.onchange = () => { state.protectEquipped = protectInput.checked; renderResults(); };
  selectAllInput.onchange = () => {
    if (selectAllInput.checked) for (const key of state.pageKeys) state.checked.add(key);
    else { state.checked.clear(); state.selectedKey = ""; }
    syncSelection();
  };

  const filterPanel = node("aside", "org-panel org-filter-panel");
  const rightTabs = node("div", "org-tabs"); rightTabs.setAttribute("role", "tablist");
  const filterTab = node("button", "org-tab active", t("web.organize_tab_filter")); filterTab.type = "button";
  const plansTab = node("button", "org-tab", t("web.organize_tab_plans")); plansTab.type = "button";
  rightTabs.append(filterTab, plansTab);

  const filterBody = node("div", "org-filter-body");
  const makeRow = (labelKey) => {
    const row = node("div", "org-row");
    const label = node("span", "org-row-label", t(labelKey));
    const control = node("div", "org-row-control");
    row.append(label, control);
    filterBody.append(row);
    return { row, control };
  };
  const typeRow = makeRow("web.organize_label_type");
  const typeChips = node("div", "org-chips"); typeRow.control.append(typeChips);
  const shapeRow = makeRow("web.organize_label_shape");
  const shapeGroups = node("div", "org-shape-groups"); shapeRow.control.append(shapeGroups);
  const qualityRow = makeRow("web.organize_label_quality");
  const qualityChips = node("div", "org-chips"); qualityRow.control.append(qualityChips);
  const mainRow = makeRow("web.organize_label_main");
  const mainSelect = node("select"); mainSelect.setAttribute("aria-label", t("web.organize_label_main"));
  const mainNote = node("div", "org-note", t("web.organize_main_note"));
  mainRow.control.append(mainSelect, mainNote);
  const suitRow = makeRow("web.organize_label_suit");
  const suitSelect = node("select"); suitSelect.setAttribute("aria-label", t("web.organize_label_suit"));
  suitRow.control.append(suitSelect);
  const subRow = makeRow("web.organize_label_sub");
  const subGrid = node("div", "org-sub-grid");
  const subHint = node("div", "org-note", t("web.organize_sub_hint"));
  subRow.control.append(subGrid, subHint);

  const plansBody = node("div", "org-plans-body");
  plansBody.hidden = true;
  const planTypes = node("div", "org-plan-types"); planTypes.setAttribute("role", "tablist");
  const discardPlanTab = node("button", "org-plan-type active", t("web.organize_plan_discard")); discardPlanTab.type = "button";
  const lockPlanTab = node("button", "org-plan-type", t("web.organize_plan_lock")); lockPlanTab.type = "button";
  planTypes.append(discardPlanTab, lockPlanTab);
  const planList = node("div", "org-plan-list");
  const plansHint = node("p", "org-note", t("web.organize_plans_hint"));
  plansBody.append(planTypes, planList, plansHint);

  const filterFoot = node("div", "org-filter-foot");
  const resetButton = node("button", "button quiet", t("web.reset_filters")); resetButton.type = "button";
  const savePlanButton = node("button", "button secondary", t("web.organize_save_plan")); savePlanButton.type = "button";
  filterFoot.append(resetButton, savePlanButton);
  filterPanel.append(rightTabs, filterBody, plansBody, filterFoot);

  layout.append(resultPanel, filterPanel);
  root.append(layout);
  mount.append(root);

  // ---- dialogs --------------------------------------------------------------
  const saveDialog = node("dialog", "org-dialog");
  const saveForm = node("div");
  const saveHeading = node("h2", "", t("web.organize_save_title"));
  const typeField = node("div", "org-field");
  const typeFieldLabel = node("span", "", t("web.organize_plan_type_label"));
  const dialogTypeRow = node("div", "org-type-row");
  const radios = [["discard", t("web.organize_plan_discard")], ["lock", t("web.organize_plan_lock")]].map(([value, label]) => {
    const wrapper = node("label");
    const input = node("input"); input.type = "radio"; input.name = "org-plan-type"; input.value = value;
    wrapper.append(input, node("span", "", label));
    dialogTypeRow.append(wrapper);
    return input;
  });
  typeField.append(typeFieldLabel, dialogTypeRow);
  const nameField = node("div", "org-field");
  const nameLabel = node("span", "", t("web.organize_plan_name_label"));
  const nameInput = node("input"); nameInput.type = "text"; nameInput.maxLength = 32; nameInput.autocomplete = "off";
  nameField.append(nameLabel, nameInput);
  const saveError = node("div", "org-dialog-error");
  const saveActions = node("div", "org-dialog-actions");
  const saveCancel = node("button", "button quiet", t("web.organize_cancel")); saveCancel.type = "button";
  const saveConfirm = node("button", "button primary", t("web.organize_save")); saveConfirm.type = "button";
  saveActions.append(saveCancel, saveConfirm);
  saveForm.append(saveHeading, typeField, nameField, saveError, saveActions);
  saveDialog.append(saveForm);
  document.body.append(saveDialog);

  const deleteDialog = node("dialog", "org-dialog");
  const deleteHeading = node("h2", "", t("web.organize_delete_title"));
  const deleteField = node("div", "org-field");
  const deleteText = node("p");
  deleteField.append(deleteText);
  const deleteActions = node("div", "org-dialog-actions");
  const deleteCancel = node("button", "button quiet", t("web.organize_cancel")); deleteCancel.type = "button";
  const deleteConfirm = node("button", "button org-action-discard", t("web.organize_delete_confirm")); deleteConfirm.type = "button";
  deleteActions.append(deleteCancel, deleteConfirm);
  deleteDialog.append(deleteHeading, deleteField, deleteActions);
  document.body.append(deleteDialog);

  function setMessage(text, error) {
    state.message = text || "";
    state.messageError = Boolean(error);
  }

  // ---- shape / chip rendering ----------------------------------------------
  function shapeGrid(cells, size) {
    const rows = cells.map((cell) => cell[0]), columns = cells.map((cell) => cell[1]);
    const r0 = Math.min(...rows), c0 = Math.min(...columns);
    const gridElement = node("span", "grid");
    gridElement.style.gridTemplateRows = `repeat(${Math.max(...rows) - r0 + 1}, ${size}px)`;
    gridElement.style.gridTemplateColumns = `repeat(${Math.max(...columns) - c0 + 1}, ${size}px)`;
    for (const [row, column] of cells) {
      const cell = node("i");
      cell.style.gridRow = row - r0 + 1; cell.style.gridColumn = column - c0 + 1;
      cell.style.width = cell.style.height = `${size}px`;
      gridElement.append(cell);
    }
    return gridElement;
  }

  function renderFilterView(meta) {
    filterTab.classList.toggle("active", state.rightTab === "filter");
    filterTab.setAttribute("aria-selected", String(state.rightTab === "filter"));
    plansTab.classList.toggle("active", state.rightTab === "plans");
    plansTab.setAttribute("aria-selected", String(state.rightTab === "plans"));
    filterBody.hidden = state.rightTab !== "filter";
    plansBody.hidden = state.rightTab !== "plans";
    resetButton.disabled = state.rightTab !== "filter";

    // Type chips
    typeChips.replaceChildren();
    for (const [value, label] of [["all", t("web.organize_type_all")], ["core", t("web.core")], ["module", t("web.module")]]) {
      const button = node("button", "org-chip" + (state.filters.type === value ? " active" : ""), label);
      button.type = "button";
      button.onclick = () => {
        state.filters.type = value;
        if (value === "core") state.filters.shapes = [];
        if (value === "module") { state.filters.main = ""; state.filters.suit = ""; }
        persistPrefs(); render();
      };
      typeChips.append(button);
    }

    // Shape icons grouped by type
    shapeRow.row.hidden = state.filters.type === "core";
    shapeGroups.replaceChildren();
    const shapeGroupsOrder = [...new Set(meta.shapes.map((shape) => shape.group))];
    for (const group of shapeGroupsOrder) {
      const list = meta.shapes.filter((shape) => shape.group === group);
      if (!list.length) continue;
      const wrap = node("div", "org-shape-group");
      wrap.append(node("div", "org-shape-group-title", shapeGroupLabel(group)));
      const chips = node("div", "org-shape-chips");
      for (const shape of list) {
        const button = node("button", "org-shape-chip" + (state.filters.shapes.includes(shape.id) ? " active" : ""));
        button.type = "button";
        button.setAttribute("aria-label", `${shapeGroupLabel(shape.group)} ${shapeLabel(shape.id)}`);
        button.title = shapeLabel(shape.id);
        button.append(shapeGrid(shape.cells, 9));
        button.onclick = () => {
          toggleArray(state.filters.shapes, shape.id);
          persistPrefs(); render();
        };
        chips.append(button);
      }
      wrap.append(chips);
      shapeGroups.append(wrap);
    }

    // Quality chips
    qualityChips.replaceChildren();
    for (const quality of meta.qualities) {
      const button = node("button", "org-chip" + (state.filters.qualities.includes(quality) ? " active" : ""));
      button.type = "button";
      button.append(node("span", "org-quality-dot", ""), node("span", "", qualityLabel(quality)));
      button.firstChild.dataset.quality = String(quality).toLowerCase();
      button.onclick = () => {
        toggleArray(state.filters.qualities, quality);
        persistPrefs(); render();
      };
      qualityChips.append(button);
    }

    // Main stat / suit only distinguish cartridges
    const showCoreRows = state.filters.type !== "module";
    mainRow.row.hidden = !showCoreRows;
    suitRow.row.hidden = !showCoreRows;
    mainNote.hidden = !(showCoreRows && state.filters.type === "all");
    fillSelect(mainSelect, meta.mains, state.filters.main, "web.organize_any", (value) => {
      state.filters.main = value; persistPrefs(); render();
    }, () => { state.filters.main = ""; });
    fillSelect(suitSelect, meta.suits.map((suit) => ({ id: suit, label: suit })), state.filters.suit, "web.organize_any", (value) => {
      state.filters.suit = value; persistPrefs(); render();
    }, () => { state.filters.suit = ""; });

    // Sub-stats: include / exclude toggles
    subGrid.replaceChildren();
    for (const stat of meta.subs) {
      const row = node("div", "org-sub-item");
      const label = node("span", "org-sub-name", stat.label); label.title = stat.label;
      const toggle = node("div", "org-sub-toggle");
      const include = node("button", "org-toggle inc" + (state.filters.include.includes(stat.id) ? " active" : ""), "○");
      const exclude = node("button", "org-toggle exc" + (state.filters.exclude.includes(stat.id) ? " active" : ""), "×");
      include.type = exclude.type = "button";
      include.title = t("web.organize_include_hint"); exclude.title = t("web.organize_exclude_hint");
      include.onclick = () => {
        state.filters.exclude = state.filters.exclude.filter((id) => id !== stat.id);
        toggleArray(state.filters.include, stat.id);
        persistPrefs(); render();
      };
      exclude.onclick = () => {
        state.filters.include = state.filters.include.filter((id) => id !== stat.id);
        toggleArray(state.filters.exclude, stat.id);
        persistPrefs(); render();
      };
      toggle.append(include, exclude);
      row.append(label, toggle);
      subGrid.append(row);
    }
  }

  function fillSelect(select, options, current, emptyKey, onChange, onCleared) {
    select.replaceChildren();
    const none = node("option", "", t(emptyKey)); none.value = "";
    select.append(none);
    for (const option of options) {
      const element = node("option", "", option.label);
      element.value = option.id;
      select.append(element);
    }
    const exists = !current || options.some((option) => option.id === current);
    if (!exists) { current = ""; onCleared(); }
    select.value = current;
    select.onchange = () => onChange(select.value);
  }

  function toggleArray(list, value) {
    const index = list.indexOf(value);
    if (index >= 0) list.splice(index, 1); else list.push(value);
  }

  function renderPlansView() {
    discardPlanTab.classList.toggle("active", state.activePlanType === "discard");
    discardPlanTab.setAttribute("aria-selected", String(state.activePlanType === "discard"));
    lockPlanTab.classList.toggle("active", state.activePlanType === "lock");
    lockPlanTab.setAttribute("aria-selected", String(state.activePlanType === "lock"));
    planList.replaceChildren();
    const visible = state.plans.filter((plan) => plan.type === state.activePlanType);
    if (!visible.length) {
      planList.append(node("div", "org-plan-empty", t("web.organize_plan_empty", planTypeLabel(state.activePlanType))));
    }
    for (const plan of visible) {
      const enabled = state.selected[plan.type].has(plan.id);
      const card = node("div", "org-plan-card" + (enabled ? " enabled" : ""));
      card.setAttribute("role", "button"); card.tabIndex = 0; card.setAttribute("aria-pressed", String(enabled));
      const check = node("span", "org-plan-check", "✓");
      const body = node("div", "org-plan-body");
      body.append(node("div", "org-plan-name", plan.name), node("div", "org-plan-summary", planSummary(plan.filters)));
      const remove = node("button", "org-plan-delete", "×"); remove.type = "button"; remove.title = t("web.organize_delete_title");
      const toggle = () => {
        const set = state.selected[plan.type];
        if (set.has(plan.id)) set.delete(plan.id); else set.add(plan.id);
        render();
      };
      card.onclick = (event) => { if (event.target !== remove) toggle(); };
      card.onkeydown = (event) => {
        if (event.target !== card) return;
        if (event.key === "Enter" || event.key === " ") { event.preventDefault(); toggle(); }
      };
      remove.onclick = (event) => {
        event.stopPropagation();
        state.pendingDeleteId = plan.id;
        deleteText.textContent = t("web.organize_delete_text", plan.name);
        deleteDialog.showModal();
        deleteCancel.focus();
      };
      card.append(check, body, remove);
      planList.append(card);
    }
  }

  function ownerName(character) {
    if (!character) return "";
    const key = uidKey(character);
    const match = (inventory()?.characters || []).find((entry) => entry && entry.uid && uidKey(entry.uid) === key);
    return match?.name || "";
  }

  function formatAttribute(attribute) {
    if (attribute.value == null) return "—";
    if (typeof attribute.value !== "number") return String(attribute.value);
    return new Intl.NumberFormat(document.documentElement.lang || "en",
      { ...(attribute.percent === true ? { style: "percent" } : {}), maximumFractionDigits: 4 }).format(attribute.value);
  }

  function detailItem() {
    return state.selectedKey ? allItems().find((entry) => uidKey(entry.uid) === state.selectedKey) : null;
  }

  function syncSelection() {
    for (const card of grid.querySelectorAll(".org-card")) {
      const selected = state.checked.has(card.dataset.uid);
      card.classList.toggle("selected", selected);
      card.setAttribute("aria-pressed", String(selected));
    }
    const keys = state.pageKeys;
    const selectedInPage = keys.filter((key) => state.checked.has(key)).length;
    selectAllInput.disabled = !keys.length;
    selectAllInput.checked = keys.length > 0 && selectedInPage === keys.length;
    selectAllInput.indeterminate = selectedInPage > 0 && selectedInPage < keys.length;
    footCount.textContent = t("web.organize_current_list", state.listCount) +
      (state.checked.size ? ` · ${t("web.selected_count", state.checked.size)}` : "");
    const planMode = state.rightTab === "plans";
    const lockBlocked = planMode ? state.activePlanType !== "lock" : state.activeTab === "locked";
    const discardBlocked = planMode ? state.activePlanType !== "discard" : state.activeTab === "discarded";
    lockButton.disabled = !state.checked.size || lockBlocked || state.busy || !canRun();
    discardButton.disabled = !state.checked.size || discardBlocked || state.busy || !canRun();
    renderDetails();
  }

  function toggleChecked(key) {
    if (state.checked.has(key)) {
      state.checked.delete(key);
      if (state.selectedKey === key) state.selectedKey = "";
    } else {
      state.checked.add(key);
      state.selectedKey = key;
    }
    syncSelection();
  }

  function anchorCard() {
    if (!state.selectedKey) return null;
    for (const card of grid.querySelectorAll(".org-card")) if (card.dataset.uid === state.selectedKey) return card;
    return null;
  }

  function positionDetails() {
    if (detailsPanel.hidden) return;
    const card = anchorCard();
    if (!card) { detailsPanel.hidden = true; return; }
    const bounds = grid.getBoundingClientRect();
    const rect = card.getBoundingClientRect();
    if (rect.bottom <= bounds.top || rect.top >= bounds.bottom) { detailsPanel.style.visibility = "hidden"; return; }
    detailsPanel.style.visibility = "visible";
    const width = detailsPanel.offsetWidth || 330;
    const height = detailsPanel.offsetHeight || 200;
    const margin = 8;
    let top = rect.top;
    if (top + height > window.innerHeight - margin) top = window.innerHeight - margin - height;
    top = Math.max(margin, top);
    // Sit over the right panel (aligned to the card row) so no card is ever covered.
    let left = bounds.right + margin;
    if (left + width > window.innerWidth - margin) {
      // Stacked / narrow layout has no panel to the right: fall back next to the card.
      if (window.innerWidth - rect.right - margin >= width) left = rect.right + margin;
      else if (rect.left - margin >= width) left = rect.left - margin - width;
      else left = Math.max(margin, window.innerWidth - margin - width);
    }
    detailsPanel.style.left = `${Math.round(left)}px`;
    detailsPanel.style.top = `${Math.round(top)}px`;
  }

  function renderDetails() {
    const item = detailItem();
    if (!item) { detailsPanel.hidden = true; detailsAttrs.replaceChildren(); return; }
    detailsIcon.replaceChildren(equipmentIcon(item, node, "org-details-icon"));
    detailsKind.textContent = t(item.kind === "core" ? "web.core" : "web.module");
    detailsName.textContent = item.name || item.item_id || "";
    const chips = [];
    if (item.quality) chips.push(node("span", "detail-chip", qualityLabel(item.quality)));
    if (item.level != null) chips.push(node("span", "detail-chip", t("web.level", item.level)));
    chips.push(node("span", "detail-chip", item.character
      ? t("web.owner_detail", ownerName(item.character) || t("web.unknown_character")) : t("web.unequipped")));
    if (item.character && item.kind === "module" && item.row && item.column)
      chips.push(node("span", "detail-chip", t("web.position", item.row, item.column)));
    if (item.locked) chips.push(node("span", "tag locked", t("web.locked")));
    if (item.discarded) chips.push(node("span", "tag discarded", t("web.discarded")));
    detailsChips.replaceChildren(...chips);
    const mainEntries = item.kind === "core" && item.main_stat ? [{ ...item.main_stat, source: "main" }] : [];
    const entries = [...mainEntries,
      ...(item.sub_stats || []).map((stat) => ({ ...stat, source: "sub" }))].filter(Boolean);
    const rows = entries.map((attribute) => {
      const row = node("div", `attribute${attribute.source === "main" ? " attribute-main" : ""}`);
      const name = node("span", "attribute-name", statLabel(attribute.id, attribute.name));
      name.append(node("small", "attribute-source", t(`web.attribute_${attribute.source}`)));
      row.append(name, node("strong", "", formatAttribute(attribute)));
      return row;
    });
    detailsAttrs.replaceChildren(...(rows.length ? rows : [node("p", "meta", t("web.no_attributes"))]));
    detailLockButton.textContent = t(item.locked ? "web.unlock" : "web.lock");
    detailDiscardButton.textContent = t(item.discarded ? "web.unmark_discarded" : "web.mark_discarded");
    detailLockButton.disabled = detailDiscardButton.disabled = state.busy || !canRun();
    detailLockButton.onclick = () => toggleDetailState("locked");
    detailDiscardButton.onclick = () => toggleDetailState("discarded");
    detailsPanel.hidden = false;
    positionDetails();
  }

  async function toggleDetailState(field) {
    const item = detailItem();
    if (!item || state.busy || !canRun()) return;
    state.busy = true; renderDetails();
    try {
      const accepted = await api("api/command", { action: "set_item_states", snapshot_id: inventory()?.snapshot_id,
        operations: [{ equipment: item.uid, field, value: !item[field] }] });
      if (accepted && accepted.id != null) trackOperation?.(accepted.id);
      if (refreshInventory) await refreshInventory();
    } catch (error) {
      setMessage((error && error.message) || t("web.request_failed"), true);
    } finally {
      state.busy = false; render();
    }
  }

  function renderResults(meta) {
    const items = allItems();
    const planMode = state.rightTab === "plans";
    const allMatched = currentMatched();
    const counts = { pending: 0, locked: 0, discarded: 0 };
    for (const item of allMatched) counts[inTab(item, "pending") ? "pending" : inTab(item, "locked") ? "locked" : "discarded"]++;
    tabsHost.replaceChildren();
    for (const [id, label] of [["pending", t("web.organize_tab_pending")], ["locked", t("web.locked")], ["discarded", t("web.discarded")]]) {
      const button = node("button", "org-state-tab" + (state.activeTab === id ? " active" : ""));
      button.type = "button"; button.setAttribute("role", "tab"); button.setAttribute("aria-selected", String(state.activeTab === id));
      button.append(label, node("span", "org-state-num", String(counts[id])));
      button.onclick = () => { state.activeTab = id; render(); };
      tabsHost.append(button);
    }
    const list = allMatched.filter((item) => inTab(item, state.activeTab));
    state.listCount = list.length;
    state.pageKeys = list.slice(0, MAX_CARDS).map((item) => uidKey(item.uid));
    const pageKeySet = new Set(state.pageKeys);
    for (const key of [...state.checked]) if (!pageKeySet.has(key)) state.checked.delete(key);
    if (state.selectedKey && !state.checked.has(state.selectedKey)) state.selectedKey = "";
    const activePlans = planMode ? enabledPlans() : [];
    let countText = planMode
      ? (activePlans.length ? t("web.organize_plan_count", list.length, items.length) : t("web.organize_choose_plan"))
      : t("web.organize_result_count", list.length, items.length);
    if (list.length > MAX_CARDS) countText += " · " + t("web.organize_preview_limit", MAX_CARDS);
    resultCount.textContent = countText;
    modeHint.textContent = planMode
      ? (activePlans.length ? t("web.organize_plan_mode_hint", activePlans.length) : t("web.organize_no_plan_mode_hint"))
      : "";

    const lockBlocked = planMode ? state.activePlanType !== "lock" : state.activeTab === "locked";
    const discardBlocked = planMode ? state.activePlanType !== "discard" : state.activeTab === "discarded";
    lockButton.disabled = !state.checked.size || lockBlocked || state.busy || !canRun();
    discardButton.disabled = !state.checked.size || discardBlocked || state.busy || !canRun();
    lockButton.title = lockBlocked
      ? t(planMode ? "web.organize_blocked_lock_plan" : "web.organize_blocked_lock_tab") : "";
    discardButton.title = discardBlocked
      ? t(planMode ? "web.organize_blocked_discard_plan" : "web.organize_blocked_discard_tab") : "";
    protectInput.disabled = discardBlocked || state.busy;

    statusText.textContent = state.message;
    statusText.hidden = !state.message;
    statusText.classList.toggle("error", state.messageError);

    const owners = new Map();
    for (const character of inventory()?.characters || [])
      if (character && character.uid && character.name) owners.set(uidKey(character.uid), character.name);

    grid.replaceChildren();
    if (!list.length) {
      grid.append(node("div", "org-empty", planMode && !activePlans.length ? t("web.organize_plan_pick_hint") : t("web.organize_empty")));
      syncSelection();
      return;
    }
    const fragment = document.createDocumentFragment();
    for (const item of list.slice(0, MAX_CARDS)) {
      const card = node("div", "org-card");
      const key = uidKey(item.uid);
      card.dataset.quality = String(item.quality || "").toLowerCase();
      card.dataset.kind = item.kind || "";
      card.dataset.uid = key;
      card.classList.toggle("selected", state.checked.has(key));
      card.tabIndex = 0;
      card.setAttribute("role", "button");
      card.setAttribute("aria-pressed", String(state.checked.has(key)));
      card.onclick = () => toggleChecked(key);
      card.onkeydown = (event) => {
        if (event.target !== card || (event.key !== "Enter" && event.key !== " ")) return;
        event.preventDefault();
        toggleChecked(key);
      };
      const thumb = equipmentIcon(item, node, "org-card-icon");
      const info = node("span", "org-card-info");
      const title = node("span", "org-card-title");
      title.append(node("span", "org-card-name", item.name || item.item_id || ""));
      if (item.level != null) title.append(node("span", "org-card-level", `+${item.level}`));
      info.append(title);
      if (item.kind === "core") {
        const mains = [...new Set(mainStatsOf(item).map((stat) => statLabel(stat.id, stat.name)).filter(Boolean))].join(" · ");
        info.append(node("span", "org-card-meta", mains || "—"));
      }
      const subNames = (item.sub_stats || []).map((stat) => statLabel(stat.id, stat.name)).filter(Boolean);
      info.append(node("span", "org-card-meta", subNames.join(" ")));
      const tags = node("span", "org-card-tags");
      if (item.character) tags.append(node("span", "org-tag equipped", owners.get(uidKey(item.character)) || t("web.organize_equipped_tag")));
      if (item.locked) tags.append(node("span", "org-tag locked", t("web.locked")));
      if (item.discarded) tags.append(node("span", "org-tag discarded", t("web.discarded")));
      card.append(thumb, info, tags);
      fragment.append(card);
    }
    grid.append(fragment);
    syncSelection();
  }

  let lastViewKey = "";
  function viewKey() {
    return JSON.stringify([state.filters, state.activeTab, state.rightTab, state.activePlanType,
      state.rightTab === "plans" ? [...state.selected[state.activePlanType]].sort() : []]);
  }
  function render() {
    if (!state.loaded) ensureLoaded();
    const key = viewKey();
    if (lastViewKey && key !== lastViewKey) { state.checked.clear(); state.selectedKey = ""; }
    lastViewKey = key;
    const meta = catalog(allItems());
    renderFilterView(meta);
    renderPlansView();
    renderResults(meta);
  }

  // ---- actions --------------------------------------------------------------
  async function applyItemState(field) {
    if (state.busy || !canRun()) return;
    const list = allItems().filter((item) => state.checked.has(uidKey(item.uid)));
    const targets = field === "locked"
      ? list.filter((item) => !item.locked)
      : list.filter((item) => !item.discarded && !(state.protectEquipped && item.character));
    if (!targets.length) {
      const skipped = field === "discarded" && state.protectEquipped && list.some((item) => item.character && !item.discarded);
      setMessage(t(field === "locked" ? "web.organize_lock_none" : skipped ? "web.organize_discard_skipped" : "web.organize_discard_none"), false);
      render();
      return;
    }
    if (targets.length > MAX_OPERATIONS) {
      setMessage(t("web.organize_limit", MAX_OPERATIONS), true);
      render();
      return;
    }
    state.busy = true; setMessage("", false); render();
    try {
      const operations = targets.map((item) => ({ equipment: item.uid, field, value: true }));
      const accepted = await api("api/command", { action: "set_item_states", snapshot_id: inventory()?.snapshot_id, operations });
      if (accepted && accepted.id != null) trackOperation?.(accepted.id);
      setMessage(t("web.organize_submitted", operations.length), false);
      if (refreshInventory) await refreshInventory();
    } catch (error) {
      setMessage((error && error.message) || t("web.request_failed"), true);
    } finally {
      state.busy = false;
      render();
    }
  }

  lockButton.onclick = () => applyItemState("locked");
  discardButton.onclick = () => applyItemState("discarded");
  filterTab.onclick = () => { state.rightTab = "filter"; render(); };
  plansTab.onclick = () => { state.rightTab = "plans"; render(); };
  discardPlanTab.onclick = () => { state.activePlanType = "discard"; render(); };
  lockPlanTab.onclick = () => { state.activePlanType = "lock"; render(); };
  resetButton.onclick = () => {
    state.filters = emptyFilters();
    state.activeTab = "pending";
    persistPrefs(); render();
  };

  function openSaveDialog() {
    const type = state.rightTab === "plans" ? state.activePlanType : "discard";
    for (const radio of radios) radio.checked = radio.value === type;
    const count = state.plans.filter((plan) => plan.type === type).length + 1;
    nameInput.value = t(type === "discard" ? "web.organize_default_discard_name" : "web.organize_default_lock_name", count);
    saveError.textContent = "";
    saveDialog.showModal();
    nameInput.focus(); nameInput.select();
  }
  function commitSaveDialog() {
    const name = nameInput.value.trim();
    if (!name) { saveError.textContent = t("web.organize_name_required"); return; }
    if (state.plans.some((plan) => plan.name === name)) { saveError.textContent = t("web.organize_name_duplicate"); return; }
    if (state.plans.length >= MAX_PLANS) return;
    const type = (radios.find((radio) => radio.checked) || radios[0]).value;
    state.plans.push({ id: `plan-${Date.now().toString(36)}-${++planSequence}`, type, name: name.slice(0, 32), filters: cloneFilters(state.filters) });
    saveDialog.close();
    persistPrefs();
    setMessage(t("web.organize_saved", planTypeLabel(type), name), false);
    render();
  }
  savePlanButton.onclick = openSaveDialog;
  saveCancel.onclick = () => saveDialog.close();
  saveConfirm.onclick = commitSaveDialog;
  nameInput.onkeydown = (event) => { if (event.key === "Enter") { event.preventDefault(); commitSaveDialog(); } };

  deleteCancel.onclick = () => { state.pendingDeleteId = null; deleteDialog.close(); };
  deleteDialog.addEventListener("close", () => { state.pendingDeleteId = null; });
  deleteConfirm.onclick = () => {
    const plan = state.plans.find((entry) => entry.id === state.pendingDeleteId);
    deleteDialog.close();
    state.pendingDeleteId = null;
    if (!plan) return;
    state.plans = state.plans.filter((entry) => entry.id !== plan.id);
    state.selected[plan.type].delete(plan.id);
    persistPrefs();
    setMessage(t("web.organize_deleted", plan.name), false);
    render();
  };

  window.addEventListener("scroll", () => { if (!detailsPanel.hidden) positionDetails(); }, true);
  window.addEventListener("resize", () => { if (!detailsPanel.hidden) positionDetails(); });
  document.addEventListener("pointerdown", (event) => {
    if (!state.selectedKey || detailsPanel.hidden) return;
    if (detailsPanel.contains(event.target) || event.target.closest?.(".org-card")) return;
    state.selectedKey = ""; syncSelection();
  });
  document.addEventListener("keydown", (event) => {
    if (event.key !== "Escape" || !state.selectedKey || saveDialog.open || deleteDialog.open) return;
    state.selectedKey = ""; syncSelection();
  });

  return {
    activate() { ensureLoaded(); render(); },
    sync() { if (!page.hidden) render(); },
  };
}
