(() => {
  "use strict";

  const RELEASE_TITLE = document.title;

  const $ = (id) => document.getElementById(id);
  const invoke = (command, args = {}) => {
    const fn = window.__TAURI__?.core?.invoke;
    if (typeof fn !== "function") return Promise.reject(new Error("请在 SEMOD免费版 程序窗口中运行"));
    return fn(command, args);
  };
  // Startup-only native calls must have a finite budget.  A stale Tauri
  // command (most commonly a config read while the app data directory is
  // being created) must not keep initialize() pending forever.  This helper
  // is intentionally not used for gameplay commands: those are allowed to
  // complete in the background and retain their normal error handling.
  function invokeStartup(command, args = {}, timeoutMs = 1500) {
    let timer = 0;
    const timeout = new Promise((_, reject) => {
      timer = window.setTimeout(() => reject(new Error("startup_native_timeout")), timeoutMs);
    });
    const native = Promise.resolve().then(() => invoke(command, args));
    return Promise.race([native, timeout]).finally(() => window.clearTimeout(timer));
  }

  async function fetchJsonAsset(path, timeoutMs = 5000) {
    const controller = typeof AbortController === "function" ? new AbortController() : null;
    const timer = window.setTimeout(() => controller?.abort(), timeoutMs);
    try {
      const response = await fetch(path, controller ? { signal: controller.signal } : undefined);
      if (!response.ok) throw new Error(`asset_http_${response.status}:${path}`);
      return await response.json();
    } catch (error) {
      if (error?.name === "AbortError") throw new Error(`asset_timeout:${path}`);
      throw error;
    } finally {
      window.clearTimeout(timer);
    }
  }

  const PAGE_META = {
    home: ["SEMOD免费版", "⌂", ""],
    players: ["玩家", "♧", "按原 SEMOD 蓝图顺序与行布局还原；左侧三角展开/收缩，按住标题条可拖动调整上下位置。"],
    maps: ["地图", "◎", "按原 SEMOD 蓝图顺序与行布局还原；左侧三角展开/收缩，按住标题条可拖动调整上下位置。"],
    actors: ["Actor", "□", "按原 SEMOD 蓝图顺序与行布局还原；左侧三角展开/收缩，按住标题条可拖动调整上下位置。"],
    other: ["其它", "◇", "按原 SEMOD 蓝图顺序与行布局还原；左侧三角展开/收缩，按住标题条可拖动调整上下位置。"],
    mod_settings: ["模组设置", "⚙", "按原 SEMOD 蓝图顺序与行布局还原；左侧三角展开/收缩，按住标题条可拖动调整上下位置。"],
    openclaw: ["OpenClaw Agent", "◉", ""],
    hidden: ["隐藏功能类", "⊘", "在这里恢复从功能页隐藏的功能类。"],
    settings: ["程序设置", "⚙", ""],
    about: ["关于", "ⓘ", ""],
  };
  const PRIMARY_PAGES = ["home", "players", "maps", "actors", "other", "mod_settings", "openclaw", "hidden"];
  const BOTTOM_PAGES = ["settings", "about"];

  const englishSelected = () => globalThis.SEMODI18n?.english() ?? false;
  const translateText = value => globalThis.SEMODI18n?.t(value) ?? String(value ?? '');
  const translateDom = root => globalThis.SEMODI18n?.translateDom(root);
  function applyLanguage() {
    globalThis.SEMODI18n?.setLanguage(state.config.language || 'system');
    translateDom(document.body);
  }
  function installLanguageObserver() { applyLanguage(); }
  function scheduleLanguageTranslation() { applyLanguage(); }
  const PLAYER_PAGES = new Set(["players", "actors", "mod_settings"]);
  const DANGEROUS = /删除|销毁|清理全图|删全部|杀死|踢出|BOOM|全部移除/;
  const LOCAL_UI_FEATURES = new Set(["WBP_MAPSELECTION:Button_VIP_1", "WBP_SEMOD_OtherMenu:Button_13"]);
  const RESOURCE_BINDINGS = new Set(["dropped_items", "hand_items", "entity_classes", "actor_classes", "static_meshes", "maps", "amse_maps"]);
  let resourceCatalogJob = null, resourceCatalogEpoch = 0, resourceCatalogNeedsRetry = false;
  const DYNAMIC_BINDINGS = new Set([
    ...RESOURCE_BINDINGS,
    "runtime_amse_autoload", "runtime_world_actors", "runtime_player_blacklist", "runtime_location_characters",
    "runtime_player_skins", "runtime_chat_presets", "runtime_sessions", "runtime_spawned_entities",
    "runtime_behavior_trees", "runtime_spawned_objects", "runtime_collected_classes", "runtime_players",
  ]);
  const BINDING_REFRESH_COMMAND = {
    runtime_player_skins: "system.get_costume_catalog",
    runtime_spawned_entities: "actor.get_spawned_entities",
    runtime_spawned_objects: "actor.get_spawned_objects",
    runtime_collected_classes: "actor.get_custom_actor_classes",
    runtime_world_actors: "actor.get_amse_selection_entries",
    runtime_amse_autoload: "actor.get_amse_autoload_entries",
  };

  // Match the authored Python event table. Unlisted inputs stay local and are
  // submitted with their owning feature, so unsupported synthetic UMG events
  // never reach the DLL.
  const VALUE_CONTROL_COMMANDS = new Map([
    ["WBP_MAPDATA.SpinBox_81", "native.control.WBP_MAPDATA.SpinBox_81.value"],
    ["WBP_MAPDATA.SpinBox_10", "native.control.WBP_MAPDATA.SpinBox_10.value"],
    ["WBP_MAPDATA.SpinBox", "native.control.WBP_MAPDATA.SpinBox.value"],
    ["WBP_PlayerAtt.SpinBox_81", "native.control.WBP_PlayerAtt.SpinBox_81.value"],
    ["WBP_PlayerAtt.SpinBox_1", "native.control.WBP_PlayerAtt.SpinBox_1.value"],
    ["WBP_PlayerAtt.SpinBox_2", "native.control.WBP_PlayerAtt.SpinBox_2.value"],
    ["WBP_PlayerAtt.SpinBox_3", "native.control.WBP_PlayerAtt.SpinBox_3.value"],
    ["WBP_PlayerAtt.SpinBox_4", "native.control.WBP_PlayerAtt.SpinBox_4.value"],
    ["WBP_PlayerAtt.SpinBox_5", "native.control.WBP_PlayerAtt.SpinBox_5.value"],
    ["WBP_PlayerAtt.SpinBox_6", "native.control.WBP_PlayerAtt.SpinBox_6.value"],
    ["WBP_PlayerAtt.SpinBox_7", "native.control.WBP_PlayerAtt.SpinBox_7.value"],
    ["WBP_PlayerAtt.SpinBox_8", "native.control.WBP_PlayerAtt.SpinBox_8.value"],
    ["WBP_PlayerAtt.SpinBox_9", "native.control.WBP_PlayerAtt.SpinBox_9.value"],
    ["WBP_PlayerAtt.SpinBox_89", "native.control.WBP_PlayerAtt.SpinBox_89.value"],
    ["WBP_PlayerModels.SpinBox_2", "native.control.WBP_PlayerModels.SpinBox_2.value"],
    ["WBP_PlayerModels.SpinBox", "native.control.WBP_PlayerModels.SpinBox.value"],
    ["WBP_PlayerModels.SpinBox_1", "native.control.WBP_PlayerModels.SpinBox_1.value"],
    ["WBP_PlayerModels.SpinBox_21", "native.control.WBP_PlayerModels.SpinBox_21.value"],
    ["WBP_PlayerModels.SpinBox_10", "native.control.WBP_PlayerModels.SpinBox_10.value"],
    ["WBP_PlayerModels.SpinBox_11", "native.control.WBP_PlayerModels.SpinBox_11.value"],
    ["WBP_PlayerPlay.SpinBox_2", "native.control.WBP_PlayerPlay.SpinBox_2.value"],
    ["WBP_PlayerPlay.SpinBox_1", "native.control.WBP_PlayerPlay.SpinBox_1.value"],
    ["WBP_PlayerPlay.SpinBox", "native.control.WBP_PlayerPlay.SpinBox.value"],
    ["WBP_PlayerPlay.SpinBox_21", "native.control.WBP_PlayerPlay.SpinBox_21.value"],
    ["WBP_SEMOD_OtherMenu.SpinBox_1", "native.control.WBP_SEMOD_OtherMenu.SpinBox_1.value"],
    ["WBP_SEMOD_OtherMenu.SpinBox_21", "native.control.WBP_SEMOD_OtherMenu.SpinBox_21.value"],
    ["WBP_SEMOD_OtherMenu.SpinBox_72", "native.control.WBP_SEMOD_OtherMenu.SpinBox_72.value"],
    ["WBP_SEMOD_OtherMenu.SpinBox", "native.control.WBP_SEMOD_OtherMenu.SpinBox.value"],
    ["WBP_ModOPTSettings.SpinBox_91", "native.control.WBP_ModOPTSettings.SpinBox_91.value"],
    ["WBP_ModOPTSettings.SpinBox_MaxRoomPlayers", "native.control.WBP_ModOPTSettings.SpinBox_MaxRoomPlayers.value"],
  ]);
  const SELECTION_CONTROL_COMMANDS = new Map([
    ["WBP_PlayerModels.ComboBoxString_66", "native.control.WBP_PlayerModels.ComboBoxString_66.selection"],
    ["WBP_ItemOpt.ComboBoxString_66", "native.control.WBP_ItemOpt.ComboBoxString_66.selection"],
    ["WBP_SEMOD_OtherMenu.ComboBoxString", "native.control.WBP_SEMOD_OtherMenu.ComboBoxString.selection"],
  ]);
  const TEXT_CONTROL_COMMANDS = new Map([
    ["WBP_PlayerModels.EditableTextBox_5", "native.control.WBP_PlayerModels.EditableTextBox_5.text"],
    ["WBP_PlayerModels.EditableTextBox", "native.control.WBP_PlayerModels.EditableTextBox.text"],
    ["WBP_PlayerModels.EditableTextBox_1", "native.control.WBP_PlayerModels.EditableTextBox_1.text"],
    ["WBP_PlayerPlay.EditableTextBox", "native.control.WBP_PlayerPlay.EditableTextBox.text"],
    ["WBP_PlayerPlay.EditableTextBox_2", "native.control.WBP_PlayerPlay.EditableTextBox_2.text"],
    ["WBP_PlayerPlay.EditableTextBox_1", "native.control.WBP_PlayerPlay.EditableTextBox_1.text"],
    ["WBP_SEMOD_OtherMenu.EditableTextBox_5", "native.control.WBP_SEMOD_OtherMenu.EditableTextBox_5.text"],
    ["WBP_SEMOD_OtherMenu.EditableTextBox_3", "native.control.WBP_SEMOD_OtherMenu.EditableTextBox_3.text"],
    ["WBP_SEMOD_OtherMenu.EditableTextBox_4", "native.control.WBP_SEMOD_OtherMenu.EditableTextBox_4.text"],
    ["WBP_SEMOD_OtherMenu.EditableTextBox_6", "native.control.WBP_SEMOD_OtherMenu.EditableTextBox_6.text"],
  ]);
  const KEY_BINDINGS = {
    "WBP_ModSettings.InputKeySelector_70": ["hotkey_open", "F4"],
    "WBP_ModSettings.InputKeySelector_177": ["hotkey_destroy_actor", ""],
    "WBP_ModSettings.InputKeySelector": ["hotkey_fly", ""],
    "WBP_ModSettings.InputKeySelector_1": ["hotkey_destroy_all_entities", ""],
  };
  // Exact runtime bindings and numeric behavior from the Python
  // SourceNodeRenderer. Layout JSON only carries a subset of these bindings.
  const SPINBOX_SPECS = new Map([
    ["WBP_MAPDATA.SpinBox_81", ["sanity_decrement_amount", 3, .1]],
    ["WBP_MAPDATA.SpinBox_10", ["elevator_movement_speed", 0, 1]],
    ["WBP_MAPDATA.SpinBox", ["max_players", 0, 1, 1, 16]],
    ["WBP_MAPTRANSFORM.SpinBox_LocationX", ["map_transform_location_x", 2, 10, -10000000, 10000000]],
    ["WBP_MAPTRANSFORM.SpinBox_LocationY", ["map_transform_location_y", 2, 10, -10000000, 10000000]],
    ["WBP_MAPTRANSFORM.SpinBox_LocationZ", ["map_transform_location_z", 2, 10, -10000000, 10000000]],
    ["WBP_MAPTRANSFORM.SpinBox_RotationX", ["map_transform_rotation_x", 2, 1, -36000, 36000]],
    ["WBP_MAPTRANSFORM.SpinBox_RotationY", ["map_transform_rotation_y", 2, 1, -36000, 36000]],
    ["WBP_MAPTRANSFORM.SpinBox_RotationZ", ["map_transform_rotation_z", 2, 1, -36000, 36000]],
    ["WBP_MAPTRANSFORM.SpinBox_ScaleX", ["map_transform_scale_x", 3, .1, -5, 5]],
    ["WBP_MAPTRANSFORM.SpinBox_ScaleY", ["map_transform_scale_y", 3, .1, -5, 5]],
    ["WBP_MAPTRANSFORM.SpinBox_ScaleZ", ["map_transform_scale_z", 3, .1, -5, 5]],
    ["WBP_MAPTRANSFORM.SpinBox_PivotX", ["map_transform_pivot_x", 2, 10, -10000000, 10000000]],
    ["WBP_MAPTRANSFORM.SpinBox_PivotY", ["map_transform_pivot_y", 2, 10, -10000000, 10000000]],
    ["WBP_MAPTRANSFORM.SpinBox_PivotZ", ["map_transform_pivot_z", 2, 10, -10000000, 10000000]],
    ["WBP_PlayerLocalition.SpinBox_85", ["player_location_x", 3, .1]],
    ["WBP_PlayerLocalition.SpinBox_169", ["player_location_y", 3, .1]],
    ["WBP_PlayerLocalition.SpinBox_225", ["player_location_z", 3, .1]],
    ["WBP_PlayerStart.SpinBox_85", ["player_start_location_x", 3, .1]],
    ["WBP_PlayerStart.SpinBox_169", ["player_start_location_y", 3, .1]],
    ["WBP_PlayerStart.SpinBox_225", ["player_start_location_z", 3, .1]],
    ["WBP_PlayerAtt.SpinBox_81", ["selected_walk_speed", 3, .1]],
    ["WBP_PlayerAtt.SpinBox_1", ["selected_sprint_speed", 3, .1]],
    ["WBP_PlayerAtt.SpinBox_2", ["selected_crouch_speed", 3, .1]],
    ["WBP_PlayerAtt.SpinBox_3", ["selected_swim_speed", 3, .1]],
    ["WBP_PlayerAtt.SpinBox_4", ["selected_jump_velocity", 3, .1]],
    ["WBP_PlayerAtt.SpinBox_5", ["selected_jump_count", 0, 1]],
    ["WBP_PlayerAtt.SpinBox_6", ["selected_max_acceleration", 3, .1]],
    ["WBP_PlayerAtt.SpinBox_7", ["selected_ground_friction", 3, .1]],
    ["WBP_PlayerAtt.SpinBox_8", ["selected_sanity", 3, .1]],
    ["WBP_PlayerAtt.SpinBox_9", ["selected_max_stamina", 3, .1]],
    ["WBP_PlayerAtt.SpinBox_89", ["selected_level", 0, 1]],
    ["WBP_PlayerModels.SpinBox_2", ["anti_void_z", 3, .1]],
    ["WBP_PlayerModels.SpinBox", ["automatic_scale", 3, .1]],
    ["WBP_PlayerModels.SpinBox_1", ["loop_hint_interval", 3, .1]],
    ["WBP_PlayerModels.SpinBox_21", ["loop_hint_duration", 3, .1]],
    ["WBP_PlayerModels.SpinBox_10", ["sound_volume", 3, .1]],
    ["WBP_PlayerModels.SpinBox_11", ["sound_pitch", 3, .1]],
    ["WBP_PlayerPlay.SpinBox_2", ["rotate_speed", 3, .1]],
    ["WBP_PlayerPlay.SpinBox_1", ["flight_speed", 3, .1]],
    ["WBP_PlayerPlay.SpinBox", ["long_jump_speed_cap", 3, .1]],
    ["WBP_PlayerPlay.SpinBox_21", ["jump_high", 3, .1]],
    ["WBP_SEMOD_OtherMenu.SpinBox_1", ["timed_message_interval", 3, .1]],
    ["WBP_SEMOD_OtherMenu.SpinBox_21", ["timed_message_duration", 3, .1]],
    ["WBP_SEMOD_OtherMenu.SpinBox_72", ["hotkey_flight_distance", 0, 1]],
    ["WBP_SEMOD_OtherMenu.SpinBox", ["other_max_players", 0, 1, 1, 255]],
    ["WBP_ModOPTSettings.SpinBox_91", ["anti_room_crash_item_limit", 0, 1]],
    ["WBP_ModOPTSettings.SpinBox_MaxRoomPlayers", ["max_room_players", 0, 1, 1, 255]],
    ["WBP_SpawnActor.SpinBox_1", ["spawn_actor_location_x", 3, .1]],
    ["WBP_SpawnActor.SpinBox_2", ["spawn_actor_location_y", 3, .1]],
    ["WBP_SpawnActor.SpinBox_3", ["spawn_actor_location_z", 3, .1]],
    ["WBP_SpawnActor.SpinBox_4", ["spawn_actor_scale_x", 3, .1]],
    ["WBP_SpawnActor.SpinBox_5", ["spawn_actor_scale_y", 3, .1]],
    ["WBP_SpawnActor.SpinBox_6", ["spawn_actor_scale_z", 3, .1]],
    ["WBP_SpawnActor.SpinBox", ["entity_movement_speed", 3, .1]],
    ["WBP_SpawnActor.SpinBox_161", ["spawn_actor_item_count", 0, 1]],
    ["WBP_SpawnObject.SpinBox_14", ["spawn_object_location_x", 3, .1]],
    ["WBP_SpawnObject.SpinBox_15", ["spawn_object_location_y", 3, .1]],
    ["WBP_SpawnObject.SpinBox_16", ["spawn_object_location_z", 3, .1]],
    ["WBP_SpawnObject.SpinBox_17", ["spawn_object_scale_x", 3, .1]],
    ["WBP_SpawnObject.SpinBox_18", ["spawn_object_scale_y", 3, .1]],
    ["WBP_SpawnObject.SpinBox_19", ["spawn_object_scale_z", 3, .1]],
    ["WBP_SpawnObject.SpinBox_20", ["spawn_object_rotation_pitch", 3, .1]],
    ["WBP_SpawnObject.SpinBox_108", ["spawn_object_rotation_yaw", 3, .1]],
    ["WBP_SpawnObject.SpinBox_22", ["spawn_object_rotation_roll", 3, .1]],
    ["WBP_SpawnObject.SpinBox_1", ["spawn_object_batch_rows", 0, 1]],
    ["WBP_SpawnObject.SpinBox_2", ["spawn_object_batch_columns", 0, 1]],
    ["WBP_SpawnObject.SpinBox_3", ["spawn_object_batch_row_spacing", 3, .1]],
    ["WBP_SpawnObject.SpinBox_4", ["spawn_object_batch_column_spacing", 3, .1]],
  ]);
  const LINE_EDIT_BINDINGS = new Map([
    ["WBP_PlayerAtt.EditableTextBox_91", "selected_player_name"],
    ["WBP_PlayerModels.EditableTextBox_5", "loop_hint_text"],
    ["WBP_PlayerModels.EditableTextBox", "player_travel_target"],
    ["WBP_PlayerPlay.EditableTextBox", "welcome_prefix"],
    ["WBP_PlayerPlay.EditableTextBox_2", "welcome_suffix"],
    ["WBP_PlayerPlay.EditableTextBox_1", "welcome_sound_path"],
    ["WBP_SEMOD_OtherMenu.EditableTextBox_5", "timed_message_text"],
    ["WBP_SEMOD_OtherMenu.EditableTextBox_3", "other_copy_content"],
    ["WBP_SEMOD_OtherMenu.EditableTextBox_4", "other_file_path"],
    ["WBP_SEMOD_OtherMenu.EditableTextBox_6", "other_audio_path"],
  ]);
  const AUTHORITATIVE_EMPTY_BINDINGS = new Set([
    ...RESOURCE_BINDINGS,
    "runtime_chat_presets", "runtime_player_skins", "runtime_spawned_entities",
    "runtime_spawned_objects", "runtime_world_actors", "runtime_player_blacklist",
    "runtime_sessions",
  ]);

  const defaultConfig = () => ({
    schema_version: 9,
    language: "system", theme: "system", theme_mode: "system", accent_mode: "system",
    poll_seconds: 1, always_on_top: true, auto_inject: false, danger_confirmation: true,
    hidden_sections: [], section_order: {}, toggle_cache: {}, map_order: [], map_list_source: "dynamic", map_dynamic_order: [],
    hotkey_open: "F4", hotkey_fly: "", hotkey_destroy_actor: "", hotkey_destroy_all_entities: "",
    hotkeys: { open_menu: "F4", fly: "", destroy_actor: "", destroy_all_entities: "", custom: [] },
    collapsed_sections: {}, hidden_categories: [], collapsed_categories: {}, pinned_items: [
      { type: "category", id: "WBP_PlayerOPT" },
      { type: "category", id: "WBP_MAPSELECTION" },
      { type: "feature", id: "WBP_SEMOD_OtherMenu:Button_4" },
    ],
    accent_color: "#009faa", background_tint_mode: "theme", background_tint: "#009faa",
    music_enabled: false, music: { enabled: false, exclude_self: true },
    game_window: { title: "EscapeTheBackrooms", keyboard_forwarding: false },
    runtime_sync: { interval_seconds: 1 },
    window: { width: 1320, height: 860, x: null, y: null, always_on_top: true, gaussian_blur: 0 },
    control_values: {}, combo_state: {},
    custom_hotkeys: [], server_browser: { filters: { steam: {}, eos: {} } },
    secommand_plugins: { loaded: [] },
  });

  const state = {
    page: "home", history: [], layout: null, features: [], featureByKey: new Map(), options: {}, runtimeOptions: {},
    mapOrder: [], mapCatalogComplete: false, mapCatalogScanning: false, mapOrderEditor: null, config: defaultConfig(), players: [], allPlayers: [], connected: false, transportConnected: false,
    connectionMessage: "DLL 未连接", controlValues: {}, comboState: {}, runtimeBindings: new Map(),
    timers: new Map(), polling: false, pollTimer: 0, runtimeStatus: {}, specialState: {}, draggedSection: null,
    // Runtime reads share one serialized Tauri/DLL lane.  Coalesce refresh
    // requests raised by action acknowledgements, lifecycle hooks and the
    // periodic poll so a single click cannot queue several full snapshots.
    pageRefreshTimer: 0, pageRefreshForce: false, pageRefreshAgain: false,
    actorRuntimeRefreshTimer: 0,
    pendingToggles: new Map(), pendingRuntimeValues: new Map(), runtimeHoldUntil: new Map(),
    toggleRevision: 0, serverBackend: "steam", serverData: { steam: null, eos: null },
    violationMessages: [], hotkeyCapture: false, customHotkeyDepth: 0, playerSelectionRevision: 0,
    flyHotkeySending: false, flyHotkeyQueued: null,
    keyboardBridgeStarted: false, keyboardTargetAvailable: false,
    actorCardEnabled: false, actorCardTimer: 0, actorCardPolling: false,
    actorListSignatures: new Map(), actorListPending: new Set(), actorListRefreshAgain: new Set(),
    pluginRuntimes: new Map(), pluginMapName: "", pluginRestoreInFlight: false,
  };

  function isLocalUiFeature(sectionId, controlName) {
    return LOCAL_UI_FEATURES.has(`${sectionId}:${controlName}`);
  }

  function create(tag, className = "", text = "") {
    const node = document.createElement(tag);
    if (className) node.className = className;
    if (text !== "") node.textContent = text;
    return node;
  }

  function button(text, className = "fluent-button", action = null) {
    const node = create("button", className, text);
    node.type = "button";
    if (action) node.addEventListener("click", action);
    return node;
  }

  function setAuthoredTooltip(node, tooltip, recursive = false) {
    if (!node || !tooltip) return;
    const text = String(tooltip);
    const targets = recursive ? [node, ...node.querySelectorAll("button, input, select, textarea, label, span")] : [node];
    targets.forEach((target) => {
      // Keep the source tooltip separate from temporary connection/VIP reasons
      // so reconnecting never permanently erases the Python UI help text.
      if (!target.dataset.authoredTooltip) target.dataset.authoredTooltip = text;
      target.title = target.dataset.authoredTooltip;
    });
  }

  function updateGameControlAvailability(node, connected = state.connected) {
    if (!node) return;
    node.disabled = node.dataset.local !== "true" &&
      (!connected || node.dataset.conditionDisabled === "true");
    node.title = String(node.dataset.authoredTooltip || "");
  }


  function showToast(message, kind = "success", duration = 4200) {
    const toast = create("div", `toast ${kind}`);
    toast.append(create("strong", "", kind === "error" ? "!" : kind === "warning" ? "!" : "✓"));
    toast.append(create("span", "", String(message || "操作完成")));
    $("noticeStack").append(toast);
    window.setTimeout(() => toast.remove(), duration);
  }

  function errorText(error) {
    return String(error?.message || error || "请求失败").replace(/^Error:\s*/, "");
  }


  async function callNative(command, params = {}, quiet = false) {
    try {
      return await invoke("native_request", { request: { command, params } });
    } catch (error) {
      if (!quiet) showToast(errorText(error), "error", 6500);
      if (/pipe|管道|not connected|Win32|unavailable/i.test(String(error))) setConnection(false, errorText(error), false);
      throw error;
    }
  }

  function setConnection(connected, message = "", transport = connected) {
    const newlyConnected = Boolean(connected) && !state.connected;
    if (Boolean(connected) !== state.connected) {
      ++resourceCatalogEpoch;resourceCatalogJob=null;resourceCatalogNeedsRetry=false;
      for (const binding of RESOURCE_BINDINGS) delete state.runtimeOptions[binding];
    }
    const connectionChanged = state.connected !== Boolean(connected);
    state.connected = Boolean(connected);
    if (newlyConnected) window.setTimeout(() => refreshResourceCatalog().catch(() => {}), 100);

    state.transportConnected = Boolean(transport);
    state.connectionMessage = message || (connected ? "已连接 DLL" : transport ? "正在连接 DLL…" : "DLL 未连接");
    const status = $("connectionStatus");
    status.textContent = state.connectionMessage;
    status.className = `connection-status ${connected ? "connected" : message ? "error" : ""}`;
    // Python places the connection controls in the Home control-center row;
    // keep the shell bar as a hidden compatibility host for its buttons.
    const bar = $("connectionBar");
    if (bar) bar.hidden = true;
    const homeLine = document.querySelector(".home-connection-line");
    if (homeLine) {
      const line = homeLine.querySelector(".connection-status");
      const spinner = homeLine.querySelector(".connection-spinner");
      if (line) {
        line.textContent = state.connectionMessage;
        line.className = `connection-status ${connected ? "connected" : message ? "error" : ""}`;
      }
      if (spinner) spinner.hidden = !(!connected && transport);
    }
    $("connectionSpinner").hidden = !(!connected && transport);
    document.querySelectorAll(".game-control").forEach((node) => {
      updateGameControlAvailability(node, connected);
    });
    document.querySelector(".debug-root")?.syncDebugAvailability?.();
    document.querySelector("[data-vehicle-status]")?.syncAvailability?.();
    if (!connected && state.actorCardEnabled) setActorCardEnabled(false);
    if (!connected) { state.pluginRuntimes.forEach(runtime => runtime.stop()); state.pluginRuntimes.clear(); }
    else if(developmentPluginHostReady)void developmentPluginBridge.wake();
    if (!connected) {
      state.actorListSignatures.clear();
      state.actorListPending.clear();
      state.actorListRefreshAgain.clear();
    }
    applyTheme();
    updateRuntimeCard();
    if (connectionChanged && state.page === "openclaw") renderOpenClaw();
  }

  function showActorCard(data) {
    return invoke("update_actor_card_window", { visible: true, data }).catch(() => {});
  }

  async function pollActorCard() {
    if (!state.actorCardEnabled || !state.connected || state.actorCardPolling) return;
    state.actorCardPolling = true;
    try {
      const data = await callNative("openclaw.get_crosshair_trace", { player_index: 0 }, true);
      if (state.actorCardEnabled) await showActorCard(data || {});
    } catch (error) {
      if (state.actorCardEnabled) await showActorCard({ error: errorText(error) });
    } finally {
      state.actorCardPolling = false;
    }
  }

  function setActorCardEnabled(enabled) {
    const value = Boolean(enabled && state.connected);
    if (value === state.actorCardEnabled && (value ? Boolean(state.actorCardTimer) : !state.actorCardTimer)) return;
    state.actorCardEnabled = value;
    clearInterval(state.actorCardTimer);
    state.actorCardTimer = 0;
    state.actorCardPolling = false;
    if (!value) {
      invoke("update_actor_card_window", { visible: false, data: {} }).catch(() => {});
      return;
    }
    showActorCard({ waiting: true });
    state.actorCardTimer = window.setInterval(pollActorCard, 100);
    pollActorCard();
  }

  async function connectDll({ quiet = false } = {}) {
    if (!quiet) setConnection(false, "正在连接 DLL…", true);
    try {
      const result = await invoke("connect_dll");
      setConnection(Boolean(result?.connected), result?.connected ? "已连接 DLL" : "DLL 未连接", true);
      if (!quiet && result?.connected) showToast("DLL 已连接", "success");
      if (result?.connected) {
        await callNative("music.set_enabled", { enabled: Boolean(state.config.music_enabled) }, true).catch(() => {});
      }
      // Do not hold the connection action (or the first usable paint) on the
      // serialized DLL/game-thread lane.  A native getter can legitimately
      // wait while a map is loading; doing this work in the click/initialize
      // promise made the whole window look frozen.  Let the browser paint and
      // warm the cache in the background instead.
      window.setTimeout(() => {
        void refreshAll(false, true).catch(() => {});
        schedulePageRuntimeRefresh(false, 350);
        void restoreManagedPlugins(null, null).catch(() => {});
      }, 0);
      return true;
    } catch (error) {
      setConnection(false, errorText(error), false);
      if (!quiet) showToast(errorText(error), "error", 7000);
      return false;
    }
  }

  async function manualInject() {
    const inject = $("injectButton");
    inject.disabled = true;
    setConnection(false, "正在检查游戏并注入 DLL…", true);
    try {
      const result = await invoke("inject_dll", { request: { process_name: "Backrooms-Win64-Shipping.exe", dll_path: "" } });
      showToast(typeof result === "string" ? result : (result?.message || "DLL 已注入"));
      await connectDll();
    } catch (error) {
      setConnection(false, errorText(error), false);
      showToast(errorText(error), "error", 7000);
    } finally {
      inject.disabled = false;
    }
  }

  function configSnapshot() {
    const hotkeys = {
      ...(state.config.hotkeys || {}),
      open_menu: normalizeKeyName(state.config.hotkey_open || "F4"),
      fly: normalizeKeyName(state.config.hotkey_fly || ""),
      destroy_actor: normalizeKeyName(state.config.hotkey_destroy_actor || ""),
      destroy_all_entities: normalizeKeyName(state.config.hotkey_destroy_all_entities || ""),
      custom: [...(state.config.custom_hotkeys || [])],
    };
    const mainWindow = {
      ...(state.config.window || {}),
      always_on_top: state.config.always_on_top !== false,
      gaussian_blur: 0,
    };
    return {
      ...state.config,
      schema_version: 9,
      theme_mode: state.config.theme || "system",
      hidden_sections: [...new Set(state.config.hidden_sections || [])],
      hidden_categories: [...new Set(state.config.hidden_sections || [])],
      collapsed_categories: { ...(state.config.collapsed_sections || {}) },
      toggle_cache: state.config.toggle_cache || {},
      background_tint_mode: state.config.background_tint_mode === "custom" ? "custom" : "theme",
      background_tint: /^#[0-9a-f]{6}$/i.test(String(state.config.background_tint || ""))
        ? String(state.config.background_tint).toLowerCase() : "#009faa",
      control_values: { ...state.controlValues },
      combo_state: { ...state.comboState },
      custom_hotkeys: [...(state.config.custom_hotkeys || [])],
      hotkeys,
      window: mainWindow,
      runtime_sync: { ...(state.config.runtime_sync || {}), interval_seconds: Number(state.config.poll_seconds || 1) },
      music: { ...(state.config.music || {}), enabled: Boolean(state.config.music_enabled) },
    };
  }

  let mapPreferenceRevision = 0;
  let savedMapPreferenceRevision = 0;
  let saveTimer = 0;
  let configRevision = 0;
  let queuedConfigRevision = 0;
  let savedConfigRevision = 0;
  let saveChain = Promise.resolve();

  function queueConfigWrite() {
    clearTimeout(saveTimer);
    saveTimer = 0;
    const revision = configRevision;
    if (revision <= queuedConfigRevision) return saveChain;
    queuedConfigRevision = revision;
    const snapshot = configSnapshot();
    const mapRevision = mapPreferenceRevision;
    const mapsDirty = mapRevision !== savedMapPreferenceRevision;
    saveChain = saveChain.catch(() => {}).then(async () => {
      try {
        // Auxiliary ordering windows update only map preferences. Preserve a
        // newer external map choice when this save changes unrelated settings.
        if (!mapsDirty) {
          const latest = await invoke("load_user_config");
          SEMapCatalog.applyPreferences(snapshot, latest);
          if (mapPreferenceRevision === mapRevision) SEMapCatalog.applyPreferences(state.config, latest);
        }
        await invoke("save_user_config", { config: snapshot });
        savedMapPreferenceRevision = Math.max(savedMapPreferenceRevision, mapRevision);
        savedConfigRevision = Math.max(savedConfigRevision, revision);
      } catch (error) {
        if (queuedConfigRevision === revision) queuedConfigRevision = savedConfigRevision;
        throw error;
      }
    });
    return saveChain;
  }

  function saveConfig({ immediate = false } = {}) {
    configRevision += 1;
    clearTimeout(saveTimer);
    if (immediate) return queueConfigWrite();
    saveTimer = window.setTimeout(queueConfigWrite, 180);
    return saveChain;
  }

  async function flushConfigSave() {
    clearTimeout(saveTimer);
    saveTimer = 0;
    if (savedConfigRevision < configRevision) queueConfigWrite();
    await saveChain.catch(() => {});
    if (savedConfigRevision < configRevision) {
      queueConfigWrite();
      await saveChain.catch(() => {});
    }
  }

  async function captureMainWindowGeometry() {
    const current = window.__TAURI__?.window?.getCurrentWindow?.();
    if (!current) return;
    try {
      const maximized = await current.isMaximized();
      if (maximized) return;
      const [position, size] = await Promise.all([current.outerPosition(), current.innerSize()]);
      if (Number(size?.width) < 200 || Number(size?.height) < 200) return;
      state.config.window = {
        ...(state.config.window || {}),
        width: Math.round(Number(size.width)),
        height: Math.round(Number(size.height)),
        x: Math.round(Number(position.x)),
        y: Math.round(Number(position.y)),
      };
    } catch (_) {}
  }

  async function restoreMainWindowGeometry() {
    const current = window.__TAURI__?.window?.getCurrentWindow?.();
    const dpi = window.__TAURI__?.dpi;
    const saved = state.config.window || {};
    try {
      if (!current || !dpi) return;
      const width = Math.max(1020, Number(saved.width || 1320));
      const height = Math.max(680, Number(saved.height || 860));
      await current.setSize(new dpi.PhysicalSize(width, height));
      if (Number.isFinite(Number(saved.x)) && Number.isFinite(Number(saved.y))) {
        await current.setPosition(new dpi.PhysicalPosition(Number(saved.x), Number(saved.y)));
      }
    } catch (_) {}
    finally {
      // Apply AFTER geometry restoration, including failed/missing geometry.
      // Read the latest setting so a user change during startup wins.
      try { await invoke("set_window_top", { enabled: state.config.always_on_top !== false }); }
      catch (error) { showToast(errorText(error), "error", 6500); }
    }
  }

  function bindWindowPersistence() {
    const current = window.__TAURI__?.window?.getCurrentWindow?.();
    if (!current) return;
    let timer = 0;
    const changed = () => {
      clearTimeout(timer);
      timer = window.setTimeout(async () => {
        await captureMainWindowGeometry();
        saveConfig();
      }, 350);
    };
    current.onMoved?.(changed).catch?.(() => {});
    current.onResized?.(changed).catch?.(() => {});
    const flush = () => {
      saveConfig({ immediate: true });
      flushConfigSave();
      captureMainWindowGeometry().finally(() => {
        saveConfig({ immediate: true });
        flushConfigSave();
      });
    };
    window.addEventListener("pagehide", flush);
    window.addEventListener("beforeunload", flush);
    document.addEventListener("visibilitychange", () => {
      if (document.visibilityState === "hidden") flush();
    });
  }

  function renderNavigation() {
    const render = (root, pages) => {
      root.replaceChildren();
      pages.forEach((pageId) => {

        const [label, icon] = PAGE_META[pageId];
        const item = button("", `rail-button ${state.page === pageId ? "active" : ""}`);
        item.dataset.page = pageId;
        item.title = label;
        item.setAttribute("aria-label", label);
        item.append(create("span", "rail-icon", icon), create("span", "rail-label", label));
        item.addEventListener("click", () => navigate(pageId));
        root.append(item);
      });
    };
    render($("pageNav"), PRIMARY_PAGES);
    render($("bottomNav"), BOTTOM_PAGES);
    // Navigation is rebuilt independently of the page body; translate it
    // immediately so switching language never leaves stale rail labels.
    if (typeof applyLanguage === "function") applyLanguage();
  }

  function navigate(pageId, push = true) {
    if (!PAGE_META[pageId] || pageId === state.page) return;
    if (push) state.history.push(state.page);
    state.page = pageId;
    renderNavigation();
    renderPage();
  }

  function controlKey(sectionId, controlName) { return `${sectionId}.${controlName}`; }

  function runtimeBindingFor(sectionId, node) {
    const key = controlKey(sectionId, node.name);
    if (node.class === "SpinBox") return SPINBOX_SPECS.get(key)?.[0] || node.runtime_binding || "";
    if (node.class === "EditableTextBox") return LINE_EDIT_BINDINGS.get(key) || node.runtime_binding || "";
    if (node.class === "ComboBoxString") {
      if (key === "WBP_PlayerModels.ComboBoxString_66") return "player_esp_color_index";
      if (key === "WBP_ItemOpt.ComboBoxString_66") return "entity_esp_color_index";
    }
    return node.runtime_binding || "";
  }

  function registerRuntimeControl(binding, entry) {
    if (!binding) return;
    const list = state.runtimeBindings.get(binding) || [];
    list.push(entry);
    state.runtimeBindings.set(binding, list);
  }

  function rememberRuntimeValue(binding, value) {
    if (!binding) return;
    const now = Date.now();
    state.runtimeHoldUntil.set(binding, now + 1500);
    state.pendingRuntimeValues.set(binding, { expected: value, expires: now + 4000 });
  }

  function runtimeValuesEqual(expected, actual) {
    if (typeof expected === "number" && typeof actual === "number") return Math.abs(expected - actual) <= .0001;
    return String(expected ?? "") === String(actual ?? "");
  }

  function shouldIgnoreStaleRuntimeValue(binding, actual) {
    const pending = state.pendingRuntimeValues.get(binding);
    if (!pending) return false;
    if (runtimeValuesEqual(pending.expected, actual)) {
      state.pendingRuntimeValues.delete(binding);
      state.runtimeHoldUntil.delete(binding);
      return false;
    }
    if (Date.now() < pending.expires) return true;
    state.pendingRuntimeValues.delete(binding);
    state.runtimeHoldUntil.delete(binding);
    return false;
  }

  function updateLocatorControls(locator, value) {
    if (!locator || !locator.includes(".")) return;
    const changed = !Object.prototype.hasOwnProperty.call(state.controlValues, locator)
      || !runtimeValuesEqual(state.controlValues[locator], value);
    state.controlValues[locator] = value;
    document.querySelectorAll(`[data-locator="${CSS.escape(locator)}"]`).forEach((element) => {
      // A control response can arrive while the user is still editing. The
      // Python renderer never lets that response overwrite the active editor;
      // the next authoritative runtime snapshot will reconcile it instead.
      if (document.activeElement === element) return;
      if (element.matches("input[type=checkbox]")) element.checked = Boolean(value);
      else if (element.tagName === "SELECT") {
        const option = [...element.options].find((item) => {
          const raw = item.dataset.value;
          return String(raw ?? item.textContent ?? "") === String(value ?? "")
            || String(item.textContent ?? "") === String(value ?? "");
        });
        if (option) element.value = option.value;
      }
      else if (element.tagName === "INPUT" || element.tagName === "TEXTAREA") element.value = String(value ?? "");
    });
    if (changed) saveConfig();
  }

  function applyControlValues(sectionId, values) {
    if (!values || typeof values !== "object") return;
    Object.entries(values).forEach(([name, value]) => {
      if (value === undefined) return;
      if (!findControlNode(sectionId, name)) return;
      updateLocatorControls(controlKey(sectionId, name), value);
    });
    refreshLocationTooltips();
  }

  function xyzTooltip(title, x, y, z) {
    const number = (value) => Number.isFinite(Number(value)) ? Number(value).toFixed(3) : "0.000";
    return `${title}\nX: ${number(x)}\nY: ${number(y)}\nZ: ${number(z)}`;
  }

  function setDynamicTooltip(node, tooltip) {
    if (!node) return;
    node.dataset.authoredTooltip = String(tooltip || "");
    node.title = node.dataset.authoredTooltip;
  }

  function refreshLocationTooltips() {
    const value = (section, control) => {
      const element = document.querySelector(`[data-section="${CSS.escape(section)}"][data-control="${CSS.escape(control)}"]`);
      const raw = element?.value ?? state.controlValues[controlKey(section, control)] ?? 0;
      return Number(raw || 0);
    };
    document.querySelectorAll('[data-section="WBP_PlayerStart"][data-control="Button_Locate"]').forEach((node) => {
      setDynamicTooltip(node, xyzTooltip("定位到的 XYZ 位置",
        value("WBP_PlayerStart", "SpinBox_85"),
        value("WBP_PlayerStart", "SpinBox_169"),
        value("WBP_PlayerStart", "SpinBox_225")));
    });
    [["Button", "定位选点 A 的位置", "amse_point_a"], ["Button_1", "定位选点 B 的位置", "amse_point_b"]].forEach(([control, label, prefix]) => {
      const valid = Boolean(state.runtimeStatus[`${prefix}_valid`])
        || ["x", "y", "z"].some((axis) => Object.prototype.hasOwnProperty.call(state.runtimeStatus, `${prefix}_${axis}`));
      document.querySelectorAll(`[data-section="WBP_AMSE"][data-control="${control}"]`).forEach((node) => {
        setDynamicTooltip(node, xyzTooltip(valid ? label : `${label}（尚未定位）`,
          state.runtimeStatus[`${prefix}_x`], state.runtimeStatus[`${prefix}_y`], state.runtimeStatus[`${prefix}_z`]));
      });
    });
  }
  function ensureControlValue(sectionId, node) {
    const key = controlKey(sectionId, node.name);
    if (!(key in state.controlValues)) {
      if (node.class === "SpinBox") state.controlValues[key] = Number(node.value || 0);
      else if (node.class === "CheckBox") state.controlValues[key] = Boolean(node.checked);
      else if (node.class === "ComboBoxString") state.controlValues[key] = node.selected || null;
      else state.controlValues[key] = node.text || node.no_key_text || "";
    }
    return state.controlValues[key];
  }

  function normalizeOption(option) {
    if (option && typeof option === "object") return { label: String(option.label ?? option.value ?? ""), value: option.value ?? option.label ?? "" };
    return { label: String(option ?? ""), value: option };
  }

  function optionsFor(binding) {
    if (binding === "maps" || binding === "amse_maps") {
      const maps = SEMapCatalog.options(state.config, state.runtimeOptions.maps || [], state.options.maps || [], state.mapOrder);
      return (binding === "amse_maps" ? SEMapCatalog.autoLoadOptions(maps) : maps).map(normalizeOption);
    }
    const dynamic = state.runtimeOptions[binding];
    if (Array.isArray(dynamic)) return dynamic.map(normalizeOption);
    if (RESOURCE_BINDINGS.has(binding)) return [];
    const authored = state.options[binding] || state.options[binding?.replace(/^runtime_/, "")];
    return Array.isArray(authored) ? authored.map(normalizeOption) : [];
  }

  function refreshMapSelectors() {
    refreshVisibleCombos(new Set(["maps", "amse_maps"]));
    state.mapOrderEditor?.refresh();
    const picker = document.querySelector('[data-map-list-source]');
    if (picker) picker.value = SEMapCatalog.source(state.config);
  }

  function saveMapPreferences(options) {
    mapPreferenceRevision += 1;
    return saveConfig(options);
  }

  async function reloadMapPreferences() {
    const revision = mapPreferenceRevision;
    if (revision !== savedMapPreferenceRevision) return;
    const config = await invoke("load_user_config");
    if (revision !== mapPreferenceRevision) return;
    if (JSON.stringify(SEMapCatalog.preferences(state.config)) === JSON.stringify(SEMapCatalog.preferences(config))) return;
    SEMapCatalog.applyPreferences(state.config, config);
    refreshMapSelectors();
  }

  function updateComboOptions(sectionId, node, select, search, filter = "") {
    const binding = select.dataset.binding || "";
    const all = optionsFor(binding);
    const key = controlKey(sectionId, node.name);
    const remembered = state.comboState[key];
    const previous = remembered?.value ?? state.controlValues[key];
    const query = filter.trim().toLocaleLowerCase();
    let filtered = query ? all.filter((item) => (item.label+" "+translateText(item.label)).toLocaleLowerCase().includes(query) || String(item.value).toLocaleLowerCase().includes(query)) : all;
    if (filtered.length > 400 && query) filtered = filtered.slice(0, 400);
    select.replaceChildren();
    if (!filtered.length) {
      const empty = create("option", "", DYNAMIC_BINDINGS.has(binding) && !state.connected ? "连接 DLL 后加载" : "暂无可用选项");
      empty.value = "";
      empty.disabled = true;
      select.append(empty);
      // Python keeps an empty runtime ComboBox interactive. Its opening event
      // performs the authoritative list request. Disabling it here prevented
      // pointerdown from ever firing and trapped the control in an empty state.
      updateGameControlAvailability(select);
      if (!query && (!remembered || (state.connected && AUTHORITATIVE_EMPTY_BINDINGS.has(binding)))) {
        state.controlValues[key] = null;
        state.comboState[key] = { index: -1, value: null, label: empty.textContent, binding };
      }
      return;
    }
    updateGameControlAvailability(select);
    let selectedIndex = -1;
    filtered.forEach((item, index) => {
      const option = create("option", "", item.label);
      option.value = String(index);
      if (DYNAMIC_BINDINGS.has(binding)) {
        option.dataset.runtimeValue = "true";
        if (["dropped_items","hand_items","entity_classes","actor_classes","static_meshes","maps","amse_maps"].includes(binding)) {
          option.setAttribute("data-i18n-resource", item.label);
          option.textContent = globalThis.SEMODI18n?.resourceLabel(item.label) ?? item.label;
        }
      }
      option.dataset.value = typeof item.value === "string" ? item.value : JSON.stringify(item.value);
      if (String(item.value) === String(previous)) selectedIndex = index;
      select.append(option);
    });
    if (selectedIndex < 0 && binding === "maps" && previous) {
      const sameName = filtered.map((item, index) => ({item,index})).filter(({item}) => SEMapCatalog.leaf(item.value).toLowerCase() === SEMapCatalog.leaf(previous).toLowerCase());
      const match = sameName.find(({item}) => /^\/Game\/Maps\/[^/]+$/i.test(String(item.value))) || (sameName.length === 1 ? sameName[0] : null);
      if (match) selectedIndex = match.index;
    }
    if (selectedIndex < 0) selectedIndex = 0;
    select.selectedIndex = selectedIndex;
    const selected = filtered[selectedIndex];
    state.controlValues[key] = selected.value;
    state.comboState[key] = { index: all.findIndex((item) => String(item.value) === String(selected.value)), value: selected.value, label: selected.label, binding };
    if (search && !filter) search.placeholder = all.length > 20 ? `搜索 ${all.length} 个选项` : "搜索选项";
  }

  async function refreshResourceCatalog(restart=false) {
    if (!state.connected) return;
    if (resourceCatalogJob) return resourceCatalogJob;
    const epoch=resourceCatalogEpoch;
    state.mapCatalogScanning = true;
    state.mapOrderEditor?.refresh();
    const work=(async()=>{
      let done=false,first=true;
      while(state.connected && epoch===resourceCatalogEpoch && !done){
        const data=await callNative("system.get_resource_catalog", first&&(restart||resourceCatalogNeedsRetry)?{restart:true}:{}, true);
        first=false;resourceCatalogNeedsRetry=Boolean(data.failed_paths?.length);
        if(!state.connected || epoch!==resourceCatalogEpoch)return;
        state.mapCatalogScanning = !data.done;
        const bindings = { ...data.options_by_binding };
        // A refresh may publish an empty/partial map set. Keep a previous full
        // snapshot visible and never persist deletions until the scan completes.
        if (state.mapCatalogComplete && !data.done) delete bindings.maps;
        if (data.done) {
          state.mapCatalogComplete = true;
          const next = SEMapCatalog.dynamicOptions(state.config, bindings.maps || [], state.options.maps || [], state.mapOrder).map(row => row.value);
          if (JSON.stringify(next) !== JSON.stringify(state.config.map_dynamic_order)) {
            state.config.map_dynamic_order = next;
            saveMapPreferences();
          }
        }
        applyRuntimeOptions({ ...data, options_by_binding: bindings }, "system.get_resource_catalog");
        state.mapOrderEditor?.refresh();
        for(const binding of RESOURCE_BINDINGS)document.querySelectorAll(`select[data-binding="${CSS.escape(binding)}"]`).forEach(select=>{
          select.title=data.done?(binding === "maps" || binding === "amse_maps" ? (SEMapCatalog.source(state.config) === "static" ? "原静态地图列表" : "动态地图列表，保留自定义顺序") : "运行时扫描结果，按首字母排序"):"正在动态扫描 · "+data.current+" / "+data.total;
          const search=select.closest(".search-combo")?.querySelector("input");
          if(search)search.title=select.title;
        });
        done=Boolean(data.done);
        if(done && data.failed_paths?.length)showToast(`动态扫描有 ${data.failed_paths.length} 个类未能加载，请重新打开列表重试`,"warning",8000);
        if(!done)await new Promise(resolve=>window.setTimeout(resolve,50));
      }
    })();
    resourceCatalogJob=work;
    try{return await work;}finally{if(resourceCatalogJob===work){resourceCatalogJob=null;state.mapCatalogScanning=false;state.mapOrderEditor?.refresh();}}
  }

  async function refreshBinding(binding) {
    if (!state.connected || !DYNAMIC_BINDINGS.has(binding)) return;
    if ((binding === "maps" || binding === "amse_maps") && SEMapCatalog.source(state.config) === "static") { refreshMapSelectors(); return; }
    if (RESOURCE_BINDINGS.has(binding)) return refreshResourceCatalog().catch(error=>showToast(errorText(error),"error"));
    try {
      const command = BINDING_REFRESH_COMMAND[binding] || "system.get_runtime_options";
      const params = command === "system.get_runtime_options" ? { opened_binding: binding, refresh_skins: binding === "runtime_player_skins", refresh_behavior_trees: binding === "runtime_behavior_trees", refresh_location_characters: binding === "runtime_location_characters", refresh_blacklist: binding === "runtime_player_blacklist", refresh_sessions: binding === "runtime_sessions" } : { opened_binding: binding };
      const data = await callNative(command, params, true);
      applyRuntimeOptions(data, command, binding);
      document.querySelectorAll(`select[data-binding="${CSS.escape(binding)}"]`).forEach((select) => {
        const section = select.dataset.section;
        const name = select.dataset.control;
        const node = findControlNode(section, name);
        if (node) updateComboOptions(section, node, select, select.closest(".search-combo")?.querySelector("input"));
      });
    } catch (_) {}
  }

  function refreshVisibleCombos(bindings = null) {
    document.querySelectorAll("select[data-binding]").forEach((select) => {
      const binding = select.dataset.binding || "";
      if (bindings && !bindings.has(binding)) return;
      const section = select.dataset.section;
      const name = select.dataset.control;
      const node = findControlNode(section, name);
      if (node) updateComboOptions(section, node, select, select.closest(".search-combo")?.querySelector("input"));
    });
  }

  // Runtime option getters return freshly allocated arrays on every poll.
  // Compare the small option records by value so an unchanged catalog does
  // not rebuild thousands of <option> nodes on the main thread.
  function optionListsEqual(previous, next) {
    if (previous === next) return true;
    if (!Array.isArray(previous) || !Array.isArray(next) || previous.length !== next.length) return false;
    for (let index = 0; index < next.length; index += 1) {
      const left = previous[index];
      const right = next[index];
      if (left === right) continue;
      if (left && right && typeof left === "object" && typeof right === "object") {
        if (String(left.value ?? "") !== String(right.value ?? "")
          || String(left.label ?? "") !== String(right.label ?? "")) return false;
      } else if (String(left ?? "") !== String(right ?? "")) return false;
    }
    return true;
  }

  function applyActorRuntimeLists(data, changed) {
    if (data.runtime_lists_included !== true) return;
    // These bindings are intentionally updated through assign() below so
    // unchanged actor catalogs keep their existing DOM options.
    // state.runtimeOptions.runtime_spawned_entities,
    // state.runtimeOptions.runtime_spawned_objects,
    // state.runtimeOptions.runtime_collected_classes,
    // state.runtimeOptions.runtime_world_actors and
    // state.runtimeOptions.runtime_amse_autoload
    const indexed = (labels, secondary = [], valueMode = "index") => (Array.isArray(labels) ? labels : []).slice(0, 5000).map((label, index) => ({
      label: secondary[index] ? `${String(label || `#${index}`)} | ${String(secondary[index])}` : String(label || `#${index}`),
      value: valueMode === "secondary" ? String(secondary[index] || "") : index,
    }));
    const assign = (binding, values) => {
      if (optionListsEqual(state.runtimeOptions[binding], values)) return;
      state.runtimeOptions[binding] = values;
      changed.add(binding);
    };
    assign("runtime_spawned_entities", indexed(data.spawned_entity_display_names, data.spawned_entity_class_paths));
    assign("runtime_spawned_objects", indexed(data.spawned_object_display_names, data.spawned_object_class_paths));
    assign("runtime_collected_classes", indexed(data.custom_class_display_names, data.custom_class_paths, "secondary"));
    const actorCount = Math.max(0, Number(data.amse_actor_count || 0));
    const deleteCount = Math.max(0, Number(data.amse_delete_record_count || 0));
    const moveCount = Math.max(0, Number(data.amse_move_record_count || 0));
    const selectionCount = Math.min(5000, actorCount + deleteCount + moveCount);
    const selectionNames = Array.isArray(data.amse_selection_display_names) ? data.amse_selection_display_names.slice(0, selectionCount) : [];
    while (selectionNames.length < selectionCount) {
      const index = selectionNames.length;
      selectionNames.push(index < actorCount ? `AMSE Actor #${index}` : index < actorCount + deleteCount ? `AMSE 销毁记录 #${index - actorCount}` : `AMSE 移动记录 #${index - actorCount - deleteCount}`);
    }
    assign("runtime_world_actors", indexed(selectionNames));
    const autoLabels = Array.isArray(data.amse_autoload_display_names) ? data.amse_autoload_display_names : [];
    const autoSaves = Array.isArray(data.amse_autoload_save_names) ? data.amse_autoload_save_names : [];
    const autoMaps = Array.isArray(data.amse_autoload_map_names) ? data.amse_autoload_map_names : [];
    const autoCount = Math.max(autoLabels.length, autoSaves.length, autoMaps.length);
    assign("runtime_amse_autoload", Array.from({ length: autoCount }, (_, index) => {
      const name = String(autoLabels[index] || `自动加载 #${index}`);
      const detail = [autoSaves[index], autoMaps[index]].filter(Boolean).join(" | ");
      return { label: detail ? `${name} | ${detail}` : name, value: index };
    }));
  }

  function requestActorList(command, force = false) {
    if (!state.connected) return;
    if (state.actorListPending.has(command)) {
      if (force) state.actorListRefreshAgain.add(command);
      return;
    }
    state.actorListPending.add(command);
    callNative(command, {}, true).then((data) => {
      applyRuntimeOptions(data, command);
    }).catch(() => {}).finally(() => {
      state.actorListPending.delete(command);
      if (state.actorListRefreshAgain.delete(command)) requestActorList(command, true);
    });
  }

  function requestActorRuntimeState(force = false) {
    if (!state.connected) return Promise.resolve();
    const snapshot = sectionSnapshot("WBP_SpawnActor");
    const entityIndex = Number(snapshot.entity_index ?? -1);
    const params = Number.isInteger(entityIndex) && entityIndex >= 0 ? { entity_index: entityIndex } : {};
    if (force) params.force_refresh = true;
    return callNative("actor.get_runtime_state", params, true).then((data) => {
      applyRuntimeState(data);
      applySpecialState("actor.get_runtime_state", data);
    }).catch(() => {});
  }

  function scheduleActorRuntimeRefresh(force = true, delay = 80) {
    if (!state.connected) return;
    clearTimeout(state.actorRuntimeRefreshTimer);
    state.actorRuntimeRefreshTimer = window.setTimeout(() => {
      state.actorRuntimeRefreshTimer = 0;
      requestActorRuntimeState(force);
    }, Math.max(0, delay));
  }

  function refreshActorAfterAction(sectionId) {
    if (!state.connected || !["WBP_SpawnActor", "WBP_SpawnObject", "WBP_AMSE"].includes(sectionId)) return;
    const commands = sectionId === "WBP_SpawnActor"
      ? ["actor.get_spawned_entities"]
      : sectionId === "WBP_SpawnObject"
        ? ["actor.get_spawned_objects", "actor.get_custom_actor_classes"]
        : ["actor.get_amse_selection_entries", "actor.get_amse_autoload_entries"];
    // The actor snapshot carries revisions/counts.  Refresh it once, then let
    // refreshActorListsForState request only the list whose revision changed;
    // this avoids three independent full-world reads after every spawn.
    scheduleActorRuntimeRefresh(true, 80);
    window.setTimeout(() => commands.forEach((command) => requestActorList(command, false)), 120);
  }

  function refreshActorListsForState(data) {
    if (!data || typeof data !== "object") return;
    const descriptors = [
      ["actor.get_spawned_entities", "spawned_entity_revision", "spawned_entity_count", "runtime_spawned_entities"],
      ["actor.get_spawned_objects", "spawned_object_revision", "spawned_object_count", "runtime_spawned_objects"],
      ["actor.get_custom_actor_classes", "custom_class_revision", "custom_class_count", "runtime_collected_classes"],
      ["actor.get_amse_autoload_entries", "amse_autoload_revision", "amse_autoload_count", "runtime_amse_autoload"],
    ];
    descriptors.forEach(([command, revisionKey, countKey, binding]) => {
      const revision = Number(data[revisionKey]);
      const count = Math.max(0, Number(data[countKey]));
      if (!Number.isInteger(revision) || !Number.isFinite(count)) return;
      const signature = `${revision}:${count}`;
      const previous = state.actorListSignatures.get(command);
      state.actorListSignatures.set(command, signature);
      const optionCount = Array.isArray(state.runtimeOptions[binding]) ? state.runtimeOptions[binding].length : 0;
      if (optionCount !== count || (previous !== signature && (count > 0 || optionCount > 0))) requestActorList(command);
    });

    const selectionValues = [
      data.amse_selection_revision,
      data.amse_actor_count,
      data.amse_delete_record_count,
      data.amse_move_record_count,
    ].map(Number);
    if (selectionValues.every(Number.isInteger)) {
      const [revision, actorCount, deleteCount, moveCount] = selectionValues;
      const count = Math.max(0, actorCount) + Math.max(0, deleteCount) + Math.max(0, moveCount);
      const command = "actor.get_amse_selection_entries";
      const signature = `${revision}:${count}`;
      const previous = state.actorListSignatures.get(command);
      state.actorListSignatures.set(command, signature);
      const options = state.runtimeOptions.runtime_world_actors;
      const optionCount = Array.isArray(options) ? options.length : 0;
      if (optionCount !== count || (previous !== signature && (count > 0 || optionCount > 0))) requestActorList(command);
    }
  }

  function applyRuntimeOptions(data, command = "", requestedBinding = "") {
    if (!data || typeof data !== "object") return;
    const changed = new Set();
    const assign = (binding, values, labels = null) => {
      if (!Array.isArray(values)) return;
      const next = labels && Array.isArray(labels)
        ? values.map((value, i) => ({ value, label: String(labels[i] ?? value) }))
        : values;
      if (!optionListsEqual(state.runtimeOptions[binding], next)) {
        state.runtimeOptions[binding] = next;
        changed.add(binding);
      }
    };
    const assignIndexed = (binding, values) => {
      if (!optionListsEqual(state.runtimeOptions[binding], values)) {
        state.runtimeOptions[binding] = values;
        changed.add(binding);
      }
    };
    const firstArray = (...values) => values.find(Array.isArray) || [];
    const indexedOptions = (names, secondary = [], valueMode = "index") => firstArray(names).slice(0, 5000).map((rawName, index) => {
      const name = String(rawName || `#${index}`);
      const extra = index < firstArray(secondary).length ? String(firstArray(secondary)[index] || "") : "";
      return { label: extra ? `${name} | ${extra}` : name, value: valueMode === "secondary" ? extra : index };
    });
    const direct = data.options_by_binding || data.options || data;
    Object.entries(direct).forEach(([key, value]) => { if (Array.isArray(value)) assign(key, value); });
    if (command === "system.get_costume_catalog") {
      // Keep the stable live UCostume object path as the option value.  The
      // integer row is only a fallback: the native catalog can be rebuilt when
      // a level changes, so a row number alone may point at another costume.
      const paths = firstArray(data.object_paths, data.paths);
      const values = paths.length
        ? paths
        : (data.values || data.indices || data.costumes || []);
      assign("runtime_player_skins", values,
        data.display_names || data.labels || data.names);
    }
    if (command === "actor.get_spawned_entities") {
      assignIndexed("runtime_spawned_entities", indexedOptions(firstArray(data.display_names, data.labels, data.names), firstArray(data.class_paths)));
    }
    if (command === "actor.get_spawned_objects") {
      assignIndexed("runtime_spawned_objects", indexedOptions(firstArray(data.display_names, data.labels, data.names), firstArray(data.class_paths)));
    }
    if (command === "actor.get_custom_actor_classes") {
      assignIndexed("runtime_collected_classes", indexedOptions(firstArray(data.display_names, data.labels, data.names), firstArray(data.class_paths, data.paths, data.values), "secondary"));
    }
    if (command === "actor.get_amse_selection_entries") {
      const names = firstArray(data.display_names, data.labels, data.names).slice(0, 5000).map(String);
      const actorCount = Math.max(0, Number(data.actor_count || 0));
      const deleteCount = Math.max(0, Number(data.delete_record_count || 0));
      const moveCount = Math.max(0, Number(data.move_record_count || 0));
      const expected = Math.min(5000, actorCount + deleteCount + moveCount);
      while (names.length < expected) {
        const index = names.length;
        names.push(index < actorCount ? `AMSE Actor #${index}` : index < actorCount + deleteCount ? `AMSE 销毁记录 #${index - actorCount}` : `AMSE 移动记录 #${index - actorCount - deleteCount}`);
      }
      assignIndexed("runtime_world_actors", indexedOptions(names.slice(0, expected || names.length)));
    }
    if (command === "actor.get_amse_autoload_entries") {
      const names = firstArray(data.display_names, data.labels, data.names).slice(0, 5000);
      const saves = firstArray(data.save_names).slice(0, 5000);
      const maps = firstArray(data.map_names).slice(0, 5000);
      const count = Math.max(names.length, saves.length, maps.length);
      assignIndexed("runtime_amse_autoload", Array.from({ length: count }, (_, index) => {
        const name = String(names[index] || `自动加载 #${index}`);
        const detail = [saves[index], maps[index]].filter(Boolean).join(" | ");
        return { label: detail ? `${name} | ${detail}` : name, value: index };
      }));
    }
    if (requestedBinding && Array.isArray(data[requestedBinding])) assign(requestedBinding, data[requestedBinding]);
    const paired = {
      runtime_sessions: "runtime_session_values",
      runtime_player_blacklist: "runtime_player_blacklist_values",
      runtime_behavior_trees: "runtime_behavior_tree_values",
      runtime_location_characters: "runtime_location_character_values",
    };
    Object.entries(paired).forEach(([binding, valueKey]) => {
      if (Array.isArray(data[binding])) assign(binding, data[valueKey]?.length ? data[valueKey] : data[binding], data[binding]);
    });
    if (Array.isArray(data.runtime_chat_presets)) assign("runtime_chat_presets", data.runtime_chat_presets.map((_value, index) => index), data.runtime_chat_presets);
    if (Array.isArray(data.runtime_violation_messages)) {
      state.violationMessages = data.runtime_violation_messages.slice(0, 5000).map(String).filter(Boolean);
      updateViolationDialog();
    }
    applyActorRuntimeLists(data, changed);
    if (changed.has("maps")) changed.add("amse_maps");
    if (changed.size) refreshVisibleCombos(changed);
  }

  function findControlNode(sectionId, controlName) {
    for (const sections of Object.values(state.layout?.pages || {})) {
      const section = sections.find((item) => item.id === sectionId);
      if (!section) continue;
      let found = null;
      (function walk(node) {
        if (!node || found) return;
        if (Array.isArray(node)) return node.forEach(walk);
        if (node.name === controlName) { found = node; return; }
        (node.children || []).forEach(walk);
      })(section.body);
      return found;
    }
    return null;
  }

  function playerPayload() {
    const selected = state.players.find((item) => Number(item.player_index) === Number($("playerSelect").value)) || state.players[0];
    const index = Number(selected?.player_index ?? $("playerSelect").value ?? 0);
    return {
      player_index: index, selected_player_index: index,
      player_name: selected?.name || "", steam_id: selected?.steam_id || "", steam_name: selected?.steam_name || "",
    };
  }

  function sectionSnapshot(sectionId) {
    const result = {};
    Object.entries(state.controlValues).forEach(([key, value]) => {
      if (!key.startsWith(`${sectionId}.`)) return;
      result[key.slice(sectionId.length + 1)] = value;
    });
    Object.entries(state.comboState).forEach(([key, meta]) => {
      if (!key.startsWith(`${sectionId}.`)) return;
      const binding = meta.binding;
      if (binding === "maps") {
        // A full package path remains stable across scanning and alphabetic sorting.
        result.map_index = -1;
        result.map_name = meta.value;
        result.map_label = meta.label;
      } else if (binding === "difficulties") result.difficulty_index = meta.index;
      else if (binding === "runtime_spawned_entities") result.entity_index = Number(meta.value ?? -1);
      else if (binding === "runtime_spawned_objects") result.object_index = Number(meta.value ?? -1);
      else if (binding === "runtime_collected_classes") { result.custom_class_index = meta.index; result.custom_class_path = String(meta.value || ""); }
      else if (binding === "runtime_world_actors") result.selection_index = Number(meta.value ?? -1);
      else if (binding === "runtime_amse_autoload") result.entry_index = Number(meta.value ?? -1);
      else if (binding === "runtime_player_blacklist") result.blacklist_index = meta.index;
      else if (binding === "runtime_player_skins") { result.skin_index = typeof meta.value === "number" ? meta.value : meta.index; result.skin_path = typeof meta.value === "string" ? meta.value : ""; }
      else if (binding === "runtime_location_characters") result.location_character_index = Number(meta.value ?? -1);
      else if (binding === "colors") result.color_index = meta.index;
      else if (binding === "dropped_items") { result.item_class_path = String(meta.value || ""); result.item_index = -1; }
      else if (binding === "hand_items") result.hand_item_class_path = String(meta.value || "");
      else if (binding === "itemopt_special_classes") result.special_index = meta.index;
      else if (binding === "weather_types") result.weather_index = meta.index;
      else if (binding === "view_modes") {
        // The native implementation consumes the authored ComboBox index:
        // 0..28 are the supplied modes and values >=30 map to 255.
        result.view_mode_index = meta.index;
        result.view_mode = meta.value;
        result.view_mode_label = meta.label;
      }
    });
    return { ...result, ...playerPayload() };
  }

  function scheduleControl(sectionId, controlName, kind, value, delay = 150) {
    const key = `${kind}:${sectionId}.${controlName}`;
    clearTimeout(state.timers.get(key));
    state.timers.set(key, window.setTimeout(() => sendControl(sectionId, controlName, kind, value), delay));
  }

  function controlCommand(sectionId, controlName, kind) {
    const key = `${sectionId}.${controlName}`;
    if (sectionId === "WBP_MAPTRANSFORM") return null;
    if (kind === "value") {
      if (VALUE_CONTROL_COMMANDS.has(key)) return VALUE_CONTROL_COMMANDS.get(key);
      if (sectionId === "WBP_SpawnActor" && new Set(["SpinBox_1", "SpinBox_2", "SpinBox_3", "SpinBox_4", "SpinBox_5", "SpinBox_6", "SpinBox_161"]).has(controlName)) return "actor.spawn_actor.set_state";
      if (sectionId === "WBP_SpawnObject" && /^SpinBox/.test(controlName)) return "actor.spawn_object.set_state";
    }
    if (kind === "selection") {
      if (SELECTION_CONTROL_COMMANDS.has(key)) return SELECTION_CONTROL_COMMANDS.get(key);
      if (sectionId === "WBP_SpawnActor" && controlName === "ComboBoxString_193") return "actor.spawn_actor.set_state";
      if (sectionId === "WBP_SpawnObject" && controlName === "ComboBoxString") return "actor.spawn_object.set_state";
    }
    if (kind === "text") {
      if (TEXT_CONTROL_COMMANDS.has(key)) return TEXT_CONTROL_COMMANDS.get(key);
      if (sectionId === "WBP_SpawnObject" && /^EditableTextBox(?:_1)?$/.test(controlName)) return "actor.spawn_object.set_state";
    }
    return null;
  }

  async function sendControl(sectionId, controlName, kind, value) {
    if (!state.connected) return;
    const command = controlCommand(sectionId, controlName, kind);
    if (!command) return;
    const payload = sectionSnapshot(sectionId);
    Object.assign(payload, { value, source_widget: sectionId, source_control: controlName });


    if (kind === "text") payload.text = String(value ?? "");
    if (kind === "selection") payload.color_index = Number(state.comboState[controlKey(sectionId, controlName)]?.index ?? -1);
    try {
      const result = await callNative(command, payload, true);
      if (result && typeof result === "object") applyRuntimeState(result);
      if (command === "actor.spawn_actor.set_state" || command === "actor.spawn_object.set_state") {
        scheduleActorRuntimeRefresh(true, 80);
      }
    }
    catch (error) { showToast(errorText(error), "error"); }
  }

  async function runFeature(sectionId, controlName, node, forcedToggle = null) {
    const feature = state.featureByKey.get(`${sectionId}:${controlName}`);
    const command = feature?.command || `native.feature.${sectionId}.${controlName}`;
    const label = feature?.title || node?.text || "功能";

    if (isLocalUiFeature(sectionId, controlName)) {

      try {
        if (sectionId === "WBP_MAPSELECTION" && controlName === "Button_VIP_1") {
          showMapOrderDialog();
        } else if (sectionId === "WBP_SEMOD_OtherMenu" && controlName === "Button_13") {
          await invoke("open_secommand_window");
        }
      } catch (error) {
        showToast(errorText(error), "error");
      }
      return;
    }
    if (!state.connected) return showToast("请先连接 DLL", "warning");

    if (state.config.danger_confirmation !== false && DANGEROUS.test(label)
      && !window.confirm(`即将执行“${label}”。该操作可能删除对象、影响玩家或改变当前关卡，确定继续吗？`)) return;
    const isToggle = Boolean(feature?.toggle || node?.toggle || node?.class === "CheckBox");
    const hasCachedState = Object.prototype.hasOwnProperty.call(state.config.toggle_cache || {}, command);
    const visualControl = document.querySelector(`[data-command="${CSS.escape(command)}"]`);
    const old = hasCachedState
      ? Boolean(state.config.toggle_cache[command])
      : Boolean(visualControl?.classList.contains("active-toggle") || /\(开\)|已开启|开启/.test(visualControl?.textContent || ""));
    const next = forcedToggle === null ? !old : Boolean(forcedToggle);
    const payload = sectionSnapshot(sectionId);
    Object.assign(payload, { source_widget: sectionId, source_control: controlName });
    if (state.customHotkeyDepth > 0) payload.invocation_source = "custom_hotkey";
    if (isToggle) {
      payload.enabled = next;
      state.config.toggle_cache[command] = next;
      state.pendingToggles.set(command, { expected: next, expires: Date.now() + 4200, confirmAfter: Date.now() + 1200, revision: ++state.toggleRevision });
      updateToggleControls(command, node);
      if (sectionId === "WBP_SEMOD_OtherMenu" && controlName === "Button") setActorCardEnabled(next);
      saveConfig();
    }
    try {
      const result = await callNative(command, payload);
      if (result && typeof result === "object") {
        applyRuntimeState(result);
        applyActionResult(sectionId, controlName, result);
      }
      refreshActorAfterAction(sectionId);
      showToast(`${label}：执行成功`);
      // Actor/Object actions are handled by the targeted refresh above.  All
      // other actions get one coalesced page refresh instead of an immediate
      // force-refresh burst on the game thread.
      if (!["WBP_SpawnActor", "WBP_SpawnObject", "WBP_AMSE"].includes(sectionId)) {
        schedulePageRuntimeRefresh(false, 120);
      }
    } catch (_) {
      if (isToggle) {
        state.pendingToggles.delete(command);
        state.config.toggle_cache[command] = old;
        updateToggleControls(command, node);
        if (sectionId === "WBP_SEMOD_OtherMenu" && controlName === "Button") setActorCardEnabled(old);
        saveConfig();
      }
    }
  }

  function applyActionResult(sectionId, controlName, result) {
    applyControlValues(sectionId, result);
    if (sectionId === "WBP_PlayerLocalition" && controlName === "Button_1") {
      applyControlValues(sectionId, {
        SpinBox_85: result.SpinBox_85 ?? result.x ?? result.location?.x ?? result.location?.X,
        SpinBox_169: result.SpinBox_169 ?? result.y ?? result.location?.y ?? result.location?.Y,
        SpinBox_225: result.SpinBox_225 ?? result.z ?? result.location?.z ?? result.location?.Z,
      });
    }
    if (sectionId === "WBP_PlayerStart" && ["Button_Locate", "Button_61"].includes(controlName)) {
      applyControlValues(sectionId, {
        SpinBox_85: result.SpinBox_85 ?? result.x ?? result.location?.x ?? result.location?.X,
        SpinBox_169: result.SpinBox_169 ?? result.y ?? result.location?.y ?? result.location?.Y,
        SpinBox_225: result.SpinBox_225 ?? result.z ?? result.location?.z ?? result.location?.Z,
      });
    }
    if (sectionId === "WBP_PlayerAtt" && controlName === "Button_20" && result.EditableTextBox_91 !== undefined) {
      applyControlValues(sectionId, { EditableTextBox_91: result.EditableTextBox_91 });
    }
    if (sectionId === "WBP_SEMOD_OtherMenu" && controlName === "Button_6" && result.session_id) {
      applyControlValues(sectionId, { EditableTextBox: String(result.session_id) });
    }
    if (sectionId === "WBP_AMSE" && ["Button", "Button_1"].includes(controlName)) {
      const prefix = controlName === "Button" ? "amse_point_a" : "amse_point_b";
      const location = result.location && typeof result.location === "object" ? result.location : {};
      const partial = { [`${prefix}_valid`]: true };
      ["x", "y", "z"].forEach((axis) => {
        const value = result[`${prefix}_${axis}`] ?? location[axis] ?? location[axis.toUpperCase()];
        if (Number.isFinite(Number(value))) partial[`${prefix}_${axis}`] = Number(value);
      });
      applyRuntimeState(partial);
    }
  }

  function updateToggleControls(command, node = null, root = document) {
    if (!Object.prototype.hasOwnProperty.call(state.config.toggle_cache || {}, command)) return;
    const on = Boolean(state.config.toggle_cache[command]);
    root.querySelectorAll(`[data-command="${CSS.escape(command)}"]`).forEach((control) => {
      if (control.matches("input[type=checkbox]")) control.checked = on;
      else if (control.tagName === "BUTTON") {
        let trueText = control.dataset.trueText || node?.state_true_text;
        let falseText = control.dataset.falseText || node?.state_false_text;
        if (!trueText && !falseText) {
          const sourceText = control.dataset.baseText || control.textContent || node?.text || "";
          const match = String(sourceText).match(/^(.*?)(?:\s*[（(](开|关)[）)])$/);
          if (match) {
            const suffix = match[0].slice(match[1].length);
            const opening = suffix.includes("（") ? "（" : "(";
            const closing = suffix.includes("）") ? "）" : ")";
            const base = match[1].trimEnd();
            control.dataset.baseText = base;
            trueText = `${base}${opening}开${closing}`;
            falseText = `${base}${opening}关${closing}`;
            control.dataset.trueText = trueText;
            control.dataset.falseText = falseText;
          }
        }
        if (trueText || falseText) control.textContent = on ? (trueText || control.textContent) : (falseText || control.textContent);
        control.classList.toggle("active-toggle", on);
      }
    });
  }

  function normalizeKeyName(value) {
    const text = String(value || "").trim();
    const aliases = {
      "": "", none: "", "请选择": "", space: "SpaceBar", spacebar: "SpaceBar", " ": "SpaceBar",
      esc: "Escape", escape: "Escape", return: "Enter", enter: "Enter", back: "Backspace",
      backspace: "Backspace", del: "Delete", delete: "Delete", ins: "Insert", insert: "Insert",
      pgup: "PageUp", pageup: "PageUp", pgdn: "PageDown", pagedown: "PageDown",
      left: "Left", right: "Right", up: "Up", down: "Down", home: "Home", end: "End",
      tab: "Tab", capslock: "CapsLock", numlock: "NumLock", scrolllock: "ScrollLock",
      pause: "Pause", printscreen: "PrintScreen", contextmenu: "Menu", menu: "Menu",
    };
    const alias = aliases[text.toLocaleLowerCase()];
    if (alias !== undefined) return alias;
    if (text.length === 1) return /[a-z]/i.test(text) ? text.toUpperCase() : text;
    if (/^F(?:[1-9]|1\d|2[0-4])$/i.test(text)) return text.toUpperCase();
    if (/^Num[0-9]$/i.test(text)) return `Num${text.slice(-1)}`;
    return text;
  }

  function keyNameFromEvent(event) {
    if (["Shift", "Control", "Alt", "Meta", "AltGraph"].includes(event.key)) return "";
    const numpad = { NumpadAdd: "NumAdd", NumpadSubtract: "NumSubtract", NumpadMultiply: "NumMultiply", NumpadDivide: "NumDivide", NumpadDecimal: "NumDecimal" };
    if (numpad[event.code]) return numpad[event.code];
    if (/^Numpad[0-9]$/.test(event.code)) return `Num${event.code.slice(-1)}`;
    const special = { " ": "SpaceBar", Spacebar: "SpaceBar", ArrowLeft: "Left", ArrowRight: "Right", ArrowUp: "Up", ArrowDown: "Down" };
    return normalizeKeyName(special[event.key] || event.key);
  }

  function displayKeyName(value) {
    const key = normalizeKeyName(value);
    const names = { "": "请选择", SpaceBar: "空格", Escape: "Esc", PageUp: "Page Up", PageDown: "Page Down", Left: "←", Right: "→", Up: "↑", Down: "↓", NumAdd: "小键盘 +", NumSubtract: "小键盘 -", NumMultiply: "小键盘 *", NumDivide: "小键盘 /", NumDecimal: "小键盘 ." };
    if (names[key] !== undefined) return names[key];
    return /^Num[0-9]$/.test(key) ? `小键盘 ${key.slice(-1)}` : key;
  }

  function setHotkeyCapture(active) {
    state.hotkeyCapture = Boolean(active);
    invoke("set_hotkey_capture", { active: state.hotkeyCapture }).catch(() => {});
  }

  function gameKeyboardTarget() {
    return {
      window_title: String(state.config.game_window?.title || "EscapeTheBackrooms"),
      process_name: "Backrooms-Win64-Shipping.exe",
    };
  }

  function updateKeyboardTargetStatus() {
    const status = document.querySelector("[data-keyboard-target-status]");
    if (!status) return;
    if (!state.keyboardBridgeStarted) status.textContent = "本次启动尚未启用原生焦点桥接。";
    else if (state.keyboardTargetAvailable) status.textContent = "已找到 EscapeTheBackrooms，普通控件操作后键盘焦点保留在游戏。";
    else status.textContent = "未找到标题和进程均匹配的游戏窗口，SEMOD 保持普通可聚焦模式。";
  }

  async function setGameKeyboardMode(inputMode, focusGame = false, enabled = null) {
    const active = enabled === null
      ? Boolean(state.keyboardBridgeStarted && state.config.game_window?.keyboard_forwarding)
      : Boolean(enabled);
    try {
      const result = await invoke("set_game_keyboard_forwarding", {
        request: { enabled: active, input_mode: Boolean(inputMode), focus_game: Boolean(focusGame), ...gameKeyboardTarget() },
      });
      state.keyboardTargetAvailable = Boolean(result?.target_available);
      updateKeyboardTargetStatus();
      return result;
    } catch (_) {
      state.keyboardTargetAvailable = false;
      updateKeyboardTargetStatus();
      return null;
    }
  }

  function isKeyboardTextInput(target) {
    if (!(target instanceof Element)) return false;
    if (target.closest("textarea, select, [contenteditable=true], .key-capture")) return true;
    const input = target.closest("input");
    if (!input) return false;
    return !["button", "submit", "reset", "checkbox", "radio"].includes(String(input.type || "text").toLowerCase());
  }

  function modalOrPopupOpen() {
    return Boolean(document.querySelector(".modal-root:not([hidden]), dialog[open], [role=dialog]:not([hidden])"));
  }

  function gameKeyNameFromEvent(event) {
    const modifiers = { Shift: "Shift", Control: "Control", Alt: "Alt", Meta: "Meta" };
    return modifiers[event.key] || keyNameFromEvent(event);
  }

  function bindGameKeyboardBridge() {
    document.addEventListener("focusin", (event) => {
      if (state.keyboardBridgeStarted && isKeyboardTextInput(event.target)) setGameKeyboardMode(true, false);
    }, true);
    document.addEventListener("pointerdown", (event) => {
      if (!state.keyboardBridgeStarted || modalOrPopupOpen()) return;
      if (isKeyboardTextInput(event.target)) setGameKeyboardMode(true, false);
      else if (!event.target.closest?.("button, a, input[type=checkbox], input[type=radio]")) {
        window.setTimeout(() => setGameKeyboardMode(false, true), 0);
      }
    }, true);
    document.addEventListener("click", (event) => {
      if (!state.keyboardBridgeStarted || modalOrPopupOpen() || isKeyboardTextInput(event.target) || state.hotkeyCapture) return;
      window.setTimeout(() => setGameKeyboardMode(false, true), 0);
    });
    const forward = (event, keyUp) => {
      if (!state.keyboardBridgeStarted || !state.keyboardTargetAvailable || state.hotkeyCapture
        || modalOrPopupOpen() || isKeyboardTextInput(event.target)) return;
      if (event.target instanceof Element && event.target.closest("button, input[type=checkbox], input[type=radio]")
        && [" ", "Enter"].includes(event.key)) return;
      const key = gameKeyNameFromEvent(event);
      if (!key) return;
      event.preventDefault();
      event.stopImmediatePropagation();
      invoke("forward_game_key", {
        request: { key, key_up: Boolean(keyUp), repeated: Boolean(event.repeat), ...gameKeyboardTarget() },
      }).then((sent) => { if (!sent) state.keyboardTargetAvailable = false; }).catch(() => { state.keyboardTargetAvailable = false; });
    };
    document.addEventListener("keydown", (event) => forward(event, false), true);
    document.addEventListener("keyup", (event) => forward(event, true), true);
  }

  function createKeySelector(initial, onChange) {
    const holder = create("div", "key-selector");
    const capture = button("", "fluent-button key-capture");
    capture.dataset.local = "true";
    let value = normalizeKeyName(initial);
    let capturing = false;
    const clear = button("⌫", "fluent-button icon-only");
    clear.title = "清除当前按键";
    const render = () => { capture.textContent = capturing ? "请按下按键…" : displayKeyName(value); clear.hidden = !value; };
    const finish = () => { if (!capturing) return; capturing = false; setHotkeyCapture(false); render(); };
    capture.addEventListener("click", () => { if (capturing) return; capturing = true; setHotkeyCapture(true); capture.focus(); render(); });
    capture.addEventListener("keydown", (event) => {
      if (!capturing || event.repeat) return;
      event.preventDefault(); event.stopPropagation();
      if (event.key === "Escape") { finish(); return; }
      const next = keyNameFromEvent(event);
      if (!next) return;
      const old = value;
      finish();
      if (onChange(next, old) === false) value = old; else value = next;
      render();
    });
    capture.addEventListener("blur", finish);
    clear.addEventListener("click", () => { const old = value; finish(); if (onChange("", old) !== false) value = ""; render(); });
    holder.append(capture, clear); render();
    return holder;
  }

  function builtinHotkeyOwners() {
    return new Map([
      [normalizeKeyName(state.config.hotkey_open || "F4"), "打开菜单"],
      [normalizeKeyName(state.config.hotkey_destroy_actor || ""), "销毁准星所指 Actor"],
      [normalizeKeyName(state.config.hotkey_fly || ""), "按住向前飞行"],
      [normalizeKeyName(state.config.hotkey_destroy_all_entities || ""), "销毁全部实体"],
    ].filter(([key]) => key));
  }

  function configureHotkeys() {
    const config = {
      open_menu: normalizeKeyName(state.config.hotkey_open || "F4"),
      destroy_actor: normalizeKeyName(state.config.hotkey_destroy_actor || ""),
      fly: normalizeKeyName(state.config.hotkey_fly || ""),
      destroy_all_entities: normalizeKeyName(state.config.hotkey_destroy_all_entities || ""),
      custom: (state.config.custom_hotkeys || []).map((row) => ({ id: String(row.id || ""), feature_id: String(row.feature_id || ""), key: normalizeKeyName(row.key) })),
    };
    invoke("configure_hotkeys", { config }).catch(() => {});
  }

  function customHotkeyOptions() {
    return state.features.map((feature) => ({
      value: `${feature.section}:${feature.control}`,
      label: `${PAGE_META[feature.page]?.[0] || feature.page} / ${feature.section_title || feature.section} / ${feature.title || feature.control}`,
    }));
  }

  function createCustomHotkeyEditor() {
    const root = create("section", "custom-hotkeys");
    root.append(create("strong", "", "自定义模组快捷键"), create("p", "help-text", "快捷键等同于点击对应功能按钮；需要参数的功能使用当前页面控件值。"));
    const rows = create("div", "custom-hotkey-rows");
    const render = () => {
      rows.replaceChildren();
      const bindings = state.config.custom_hotkeys || [];
      if (!bindings.length) rows.append(create("p", "help-text", "尚未添加自定义快捷键。"));
      const options = customHotkeyOptions();
      bindings.forEach((binding) => {
        const row = create("div", "custom-hotkey-row");
        const select = create("select", "fluent-select custom-hotkey-feature");
        select.dataset.local = "true"; options.forEach((option) => { const item = create("option", "", option.label); item.value = option.value; item.selected = option.value === binding.feature_id; select.append(item); });
        select.addEventListener("change", () => { binding.feature_id = select.value; saveConfig(); configureHotkeys(); });
        const selector = createKeySelector(binding.key || "", (next) => {
          const normalized = normalizeKeyName(next);
          const builtin = normalized ? builtinHotkeyOwners().get(normalized) : "";
          const other = normalized
            ? bindings.find((item) => item.id !== binding.id && normalizeKeyName(item.key) === normalized)
            : null;
          if (builtin || other) {
            const otherFeature = state.features.find((feature) => `${feature.section}:${feature.control}` === other?.feature_id);
            const owner = builtin ? `原有快捷键“${builtin}”` : `功能“${otherFeature?.title || "其他功能"}”`;
            showToast(`该按键已绑定到${owner}。`, "warning", 3500);
            return false;
          }
          binding.key = next; saveConfig(); configureHotkeys(); render(); return true;
        });
        const remove = button("⌫", "fluent-button icon-only"); remove.title = "删除这条快捷键绑定";
        remove.addEventListener("click", () => { state.config.custom_hotkeys = bindings.filter((item) => item.id !== binding.id); saveConfig(); configureHotkeys(); render(); });
        row.append(select, selector, remove);
        const key = normalizeKeyName(binding.key);
        const builtin = key ? builtinHotkeyOwners().get(key) : "";
        const other = key ? bindings.find((item) => item.id !== binding.id && normalizeKeyName(item.key) === key) : null;
        if (builtin || other) {
          const otherFeature = state.features.find((feature) => `${feature.section}:${feature.control}` === other?.feature_id);
          const owner = builtin ? `原有快捷键“${builtin}”` : `“${otherFeature?.title || "其他功能"}”`;
          row.append(create("span", "hotkey-conflict", `快捷键冲突：已被${owner}占用，当前绑定不会执行`));
        }
        rows.append(row);
      });
    };
    const add = button("＋ 添加快捷键", "fluent-button primary"); add.addEventListener("click", () => {
      const options = customHotkeyOptions(); if (!options.length) return;
      const used = new Set((state.config.custom_hotkeys || []).map((row) => row.feature_id));
      const feature = options.find((option) => !used.has(option.value)) || options[0];
      state.config.custom_hotkeys ||= [];
      state.config.custom_hotkeys.push({ id: globalThis.crypto?.randomUUID?.() || `${Date.now()}-${Math.random()}`, feature_id: feature.value, key: "" });
      saveConfig(); render();
    });
    root.append(rows, add); render(); return root;
  }

  async function triggerCustomHotkey(featureId) {
    const [sectionId, controlName] = String(featureId || "").split(":");
    const node = findControlNode(sectionId, controlName);
    if (!sectionId || !controlName || !node) return;
    state.customHotkeyDepth += 1;
    try { await runFeature(sectionId, controlName, node); }
    finally { state.customHotkeyDepth = Math.max(0, state.customHotkeyDepth - 1); }
  }

  async function sendFlyHotkey(enabled) {
    state.flyHotkeyQueued = Boolean(enabled);
    if (state.flyHotkeySending) return;
    state.flyHotkeySending = true;
    try {
      while (state.flyHotkeyQueued !== null) {
        const next = state.flyHotkeyQueued;
        state.flyHotkeyQueued = null;
        await callNative("native.hotkey.fly_state", { enabled: next }, true).catch(() => {});
      }
    } finally { state.flyHotkeySending = false; }
  }

  function isSourceHidden(section, node) {
    return (state.layout?.source_hidden_controls || []).some((item) => item.source_file === section.source_file && item.object === node.name && item.class === node.class);
  }

  function renderNode(node, section) {
    if (!node || isSourceHidden(section, node)) return null;
    const sectionId = section.id;
    if (["VerticalBox", "CanvasPanel", "Border", "ScrollBox"].includes(node.class)) {
      const box = create("div", "legacy-vertical");
      (node.children || []).forEach((child) => { const rendered = renderNode(child, section); if (rendered) box.append(rendered); });
      if (node.tooltip) setAuthoredTooltip(box, node.tooltip, true);
      return box;
    }
    if (node.class === "HorizontalBox") {
      const row = create("div", "legacy-horizontal");

      (node.children || []).forEach((child) => { const rendered = renderNode(child, section); if (rendered) row.append(rendered); });
      if (node.tooltip) setAuthoredTooltip(row, node.tooltip, true);
      return row;
    }
    if (node.class === "TextBlock") {
      const text = create("span", `legacy-text ${node.runtime_binding ? "runtime-text" : ""}`, node.text || "");
      if (node.runtime_binding) {
        registerRuntimeControl(node.runtime_binding, { element: text, node, kind: "label", sectionId });
      }
      if (node.text && !/[：:]$/.test(node.text) && (node.text.length < 18 || /生成|静态网格体|自定义|聊天相关|其它杂类|字幕提示|飞行/.test(node.text))) text.classList.add("strong-label");
      if (node.tooltip) setAuthoredTooltip(text, node.tooltip);
      return text;
    }
    if (node.class === "Button" || node.class === "LogButton") {
      const feature = state.featureByKey.get(`${sectionId}:${node.name}`);
      const command = feature?.command || `native.feature.${sectionId}.${node.name}`;

      const localUi = isLocalUiFeature(sectionId, node.name);
      const action = button(node.text || feature?.title || "执行", "fluent-button game-control");
      action.dataset.command = command;
      action.dataset.section = sectionId;
      action.dataset.control = node.name;
      if (localUi) action.dataset.local = "true";
      if (node.state_true_text) action.dataset.trueText = node.state_true_text;
      if (node.state_false_text) action.dataset.falseText = node.state_false_text;
      const isToggle = Boolean(feature?.toggle || node?.toggle);
      if (isToggle) {
        // Most authored Blueprint buttons encode their state in the title
        // itself (for example "无敌(关)") instead of separate fields.
        // Preserve that wording and derive the matching on/off pair once.
        const sourceText = String(node.text || feature?.title || "执行");
        action.dataset.baseText = sourceText;
        if (!action.dataset.trueText && !action.dataset.falseText) {
          const match = sourceText.match(/^(.*?)(?:\s*[（(](开|关)[）)])$/);
          if (match) {
            const suffix = match[0].slice(match[1].length);
            const opening = suffix.includes("（") ? "（" : "(";
            const closing = suffix.includes("）") ? "）" : ")";
            action.dataset.baseText = match[1].trimEnd();
            action.dataset.trueText = `${action.dataset.baseText}${opening}开${closing}`;
            action.dataset.falseText = `${action.dataset.baseText}${opening}关${closing}`;
          }
        }
      }
      if (node.tooltip) setAuthoredTooltip(action, node.tooltip);
      updateGameControlAvailability(action);
      action.disabled = localUi ? false : !state.connected;
      if (node.class === "LogButton") action.addEventListener("click", () => showViolationLogs());
      else action.addEventListener("click", () => runFeature(sectionId, node.name, node));
      const binding = runtimeBindingFor(sectionId, node);
      if (binding) registerRuntimeControl(binding, { element: action, node, kind: "button", sectionId, command });
      return action;
    }
    if (node.class === "SpinBox") {
      const key = controlKey(sectionId, node.name);
      const spec = SPINBOX_SPECS.get(key) || [];
      const binding = spec[0] || node.runtime_binding || "";

      const holder = create("div", "number-field legacy-input");
      const input = create("input", "game-control");
      input.type = "number";
      input.dataset.section = sectionId;
      input.dataset.control = node.name;
      input.dataset.locator = key;
      input.value = String(ensureControlValue(sectionId, node));
      input.step = String(spec[2] ?? (Number.isInteger(Number(node.value)) && Number(node.value) !== 0 ? 1 : .1));
      if (spec[3] !== undefined || node.minimum !== undefined) input.min = String(spec[3] ?? node.minimum);
      if (spec[4] !== undefined || node.maximum !== undefined) input.max = String(spec[4] ?? node.maximum);
      input.disabled = !state.connected;
      const set = () => {
        state.controlValues[key] = Number(input.value || 0);
        rememberRuntimeValue(binding, state.controlValues[key]);
        saveConfig();
        scheduleControl(sectionId, node.name, "value", state.controlValues[key], sectionId === "WBP_MAPTRANSFORM" ? 300 : 120);
        refreshLocationTooltips();
      };
      input.addEventListener("input", set);
      input.addEventListener("change", () => {
        clearTimeout(state.timers.get(`value:${sectionId}.${node.name}`));
        sendControl(sectionId, node.name, "value", Number(input.value || 0));
      });
      const steppers = create("span", "number-steppers");
      const up = button("⌃", "number-step");
      const down = button("⌄", "number-step");
      up.tabIndex = down.tabIndex = -1;
      up.addEventListener("click", () => { input.stepUp(); input.dispatchEvent(new Event("input")); });
      down.addEventListener("click", () => { input.stepDown(); input.dispatchEvent(new Event("input")); });
      steppers.append(up, down);
      holder.append(input, steppers);
      if (node.tooltip) setAuthoredTooltip(holder, node.tooltip, true);
      // Python deliberately treats MapTransform as an apply-on-click form.
      if (binding && sectionId !== "WBP_MAPTRANSFORM") registerRuntimeControl(binding, { element: input, node, kind: "number", sectionId, locator: key });
      return holder;
    }
    if (node.class === "EditableTextBox" || node.class === "MultiLineEditableTextBox") {
      const key = controlKey(sectionId, node.name);

      const input = create(node.class === "MultiLineEditableTextBox" ? "textarea" : "input", `${node.class === "MultiLineEditableTextBox" ? "fluent-textarea" : "fluent-input"} legacy-input game-control`);
      if (input.tagName === "INPUT") input.type = "text";
      input.value = String(ensureControlValue(sectionId, node) ?? "");
      input.placeholder = node.hint || "";
      input.dataset.section = sectionId;
      input.dataset.control = node.name;
      input.dataset.locator = key;
      input.disabled = !state.connected;
      const binding = runtimeBindingFor(sectionId, node);
      input.addEventListener("input", () => { state.controlValues[key] = input.value; rememberRuntimeValue(binding, input.value); saveConfig(); scheduleControl(sectionId, node.name, "text", input.value, 180); });
      input.addEventListener("change", () => {
        clearTimeout(state.timers.get(`text:${sectionId}.${node.name}`));
        sendControl(sectionId, node.name, "text", input.value);
      });
      if (node.tooltip) setAuthoredTooltip(input, node.tooltip);
      if (binding) registerRuntimeControl(binding, { element: input, node, kind: "text", sectionId, locator: key });
      return input;
    }
    if (node.class === "ComboBoxString") {
      const key = controlKey(sectionId, node.name);

      ensureControlValue(sectionId, node);
      const binding = state.layout.combo_bindings?.[key] || node.runtime_binding || "";
      const options = optionsFor(binding);
      const holder = create("div", options.length > 20 || DYNAMIC_BINDINGS.has(binding) ? "search-combo" : "simple-combo");
      let search = null;
      if (holder.classList.contains("search-combo")) {
        search = create("input", "fluent-input combo-search game-control");
        search.type = "search";
        search.placeholder = "搜索选项";
        search.disabled = !state.connected;
        holder.append(search);
      }
      const select = create("select", "fluent-select combo-select game-control");
      select.dataset.binding = binding;
      select.dataset.section = sectionId;
      select.dataset.control = node.name;
      select.dataset.locator = key;
      updateComboOptions(sectionId, node, select, search);
      select.disabled = select.disabled || !state.connected;
      if (search) {
        let filterTimer = 0;
        search.addEventListener("input", () => { clearTimeout(filterTimer); filterTimer = window.setTimeout(() => updateComboOptions(sectionId, node, select, search, search.value), 90); });
      }
      select.addEventListener("pointerdown", () => refreshBinding(binding), { once: false });
      select.addEventListener("keydown", (event) => {
        if ([" ", "Enter", "ArrowDown", "F4"].includes(event.key)) refreshBinding(binding);
      });
      select.addEventListener("change", () => {
        const option = select.selectedOptions[0];
        const all = optionsFor(binding);
        const raw = option?.dataset.value ?? "";
        const matched = all.find((item) => String(item.value) === raw || JSON.stringify(item.value) === raw) || all[select.selectedIndex] || { value: raw, label: option?.textContent || raw };
        state.controlValues[key] = matched.value;
        state.comboState[key] = { index: all.findIndex((item) => String(item.value) === String(matched.value)), value: matched.value, label: matched.label, binding };
        rememberRuntimeValue(runtimeBindingFor(sectionId, node), matched.value);
        saveConfig();
        if (sectionId === "WBP_SEMOD_OtherMenu" && node.name === "ComboBoxString") state.controlValues[controlKey(sectionId, "EditableTextBox_2")] = matched.label;
        sendControl(sectionId, node.name, "selection", state.comboState[key].index);
      });
      holder.append(select);
      if (node.tooltip) setAuthoredTooltip(holder, node.tooltip, true);
      const runtimeBinding = runtimeBindingFor(sectionId, node);
      if (runtimeBinding && sectionId !== "WBP_MAPTRANSFORM") registerRuntimeControl(runtimeBinding, { element: select, node, kind: "select", sectionId, locator: key, optionBinding: binding });
      return holder;
    }
    if (node.class === "CheckBox") {
      const feature = state.featureByKey.get(`${sectionId}:${node.name}`);
      const command = feature?.command || `native.feature.${sectionId}.${node.name}`;

      const label = create("label", "check-control");
      if (node.tooltip) setAuthoredTooltip(label, node.tooltip, true);
      const input = create("input", "game-control");
      input.type = "checkbox";
      input.dataset.command = command;
      input.dataset.section = sectionId;
      input.dataset.control = node.name;
      input.dataset.locator = controlKey(sectionId, node.name);
      input.checked = command in state.config.toggle_cache ? Boolean(state.config.toggle_cache[command]) : Boolean(ensureControlValue(sectionId, node));
      input.disabled = !state.connected;
      input.addEventListener("change", () => runFeature(sectionId, node.name, node, input.checked));
      label.append(input, create("span", "", node.text || feature?.title || "启用"));
      const binding = runtimeBindingFor(sectionId, node);
      if (binding) registerRuntimeControl(binding, { element: input, node, kind: "checkbox", sectionId, command, locator: controlKey(sectionId, node.name) });
      return label;
    }
    if (node.class === "InputKeySelector") {
      const key = controlKey(sectionId, node.name);
      const [configKey, defaultKey] = KEY_BINDINGS[`${sectionId}.${node.name}`] || [`hotkey_${sectionId}_${node.name}`, ""];
      const selector = createKeySelector(state.config[configKey] || defaultKey || "", (normalized) => {
        state.controlValues[key] = normalized;
        state.config[configKey] = normalized;
        saveConfig();
        configureHotkeys();
      });
      if (node.tooltip) setAuthoredTooltip(selector, node.tooltip, true);
      return selector;
    }
    return null;
  }

  function sectionById(sectionId) {
    for (const sections of Object.values(state.layout?.pages || {})) {
      const found = sections.find((item) => item.id === sectionId);
      if (found) return found;
    }
    return null;
  }

  function sectionCollapsed(sectionId) { return Boolean(state.config.collapsed_sections?.[sectionId]); }

  function createSectionCard(section, { pinned = false, featureOnly = "" } = {}) {
    const card = create("article", `section-card ${sectionCollapsed(section.id) ? "collapsed" : ""}`);
    card.dataset.sectionId = section.id;
    // Section reordering is implemented with Pointer Events below.  Leaving
    // the native HTML5 draggable flag enabled makes WebView2 start a second
    // drag session (and shows the forbidden cursor on some controls).
    card.draggable = false;
    const header = create("header", "section-header");
    const collapse = button("▼", "fluent-button icon-only section-toggle");
    collapse.title = "展开或收起";
    collapse.addEventListener("click", (event) => {
      event.stopPropagation();
      card.classList.toggle("collapsed");
      state.config.collapsed_sections ||= {};
      state.config.collapsed_sections[section.id] = card.classList.contains("collapsed");
      saveConfig();
    });
    header.append(collapse, create("span", "section-drag", pinned ? "" : "↕"), create("span", "section-title", section.title));
    if (!pinned) {
      const pin = button("♧", "fluent-button icon-only");
      pin.title = "固定到主页";
      pin.addEventListener("click", (event) => { event.stopPropagation(); addPin("category", section.id); });
      const hide = button("⊘", "fluent-button icon-only");
      hide.title = "隐藏功能类";
      hide.addEventListener("click", (event) => { event.stopPropagation(); hideSection(section.id); });
      header.append(pin, hide);
    } else {
      const remove = button("⊘", "fluent-button icon-only", () => removePin(featureOnly ? "feature" : "category", featureOnly ? `${section.id}:${featureOnly}` : section.id));
      remove.title = "从主页移除";
      header.append(remove);
    }
    header.addEventListener("dblclick", () => collapse.click());
    const body = create("div", "section-body");
    if (featureOnly) {
      let target = null;
      (function walk(node) { if (!node || target) return; if (Array.isArray(node)) return node.forEach(walk); if (node.name === featureOnly) target = node; else (node.children || []).forEach(walk); })(section.body);
      const rendered = target ? renderNode(target, section) : null;
      if (rendered) body.append(rendered);
    } else {
      const rendered = renderNode(section.body, section);
      if (rendered) body.append(rendered);
      if (!pinned && section.id === "WBP_ModSettings") body.append(createCustomHotkeyEditor());
    }
    card.append(header, body);
    if (!pinned) bindSectionDrag(card);
    // Controls now exist in the document. Apply persisted toggle labels/states
    // after insertion so the first render matches the DLL/cache snapshot.
    card.querySelectorAll("[data-command]").forEach((control) => {
      const command = control.dataset.command;
      if (command) updateToggleControls(command, section.body && findLayoutNode(section.body, control.dataset.control), card);
    });
    return card;
  }

  function findLayoutNode(root, name) {
    if (!root || !name) return null;
    if (Array.isArray(root)) {
      for (const item of root) { const found = findLayoutNode(item, name); if (found) return found; }
      return null;
    }
    if (root.name === name) return root;
    for (const child of root.children || []) { const found = findLayoutNode(child, name); if (found) return found; }
    return null;
  }

  function bindSectionDrag(card) {
    const handle = card.querySelector(".section-header");
    if (!handle) return;
    handle.addEventListener("pointerdown", (event) => {
      if (event.button !== 0 || event.target.closest("button")) return;
      event.preventDefault();
      handle.setPointerCapture?.(event.pointerId);
      state.draggedSection = { card, pointerId: event.pointerId, startX: event.clientX, startY: event.clientY, active: false };
    });
    handle.addEventListener("dragstart", (event) => event.preventDefault());
  }

  // Listen on document rather than only on the title element.  Pointer
  // capture is supported by current WebView2, but document-level handling is
  // also needed when the pointer crosses a scrolling container or capture is
  // released by the host window while a category is being reordered.
  function moveSectionDrag(event) {
    const drag = state.draggedSection;
    if (!drag || drag.pointerId !== event.pointerId) return;
    if (!drag.active && Math.hypot(event.clientX - drag.startX, event.clientY - drag.startY) < 5) return;
    drag.active = true;
    event.preventDefault();
    drag.card.classList.add("dragging");
    const cards = [...$("pageRoot").querySelectorAll(":scope > .section-card[data-section-id]:not([data-section-fixed])")].filter((item) => item !== drag.card);
    const target = cards.find((item) => {
      const rect = item.getBoundingClientRect();
      return event.clientY < rect.top + rect.height / 2;
    });
    cards.forEach((item) => item.classList.remove("drag-over"));
    if (target) {
      target.classList.add("drag-over");
      target.parentElement.insertBefore(drag.card, target);
    } else if (cards.length) {
      const last = cards[cards.length - 1];
      const fixedFooter = last.parentElement.querySelector(":scope > [data-section-fixed='footer']");
      last.parentElement.insertBefore(drag.card, fixedFooter || null);
      last.classList.add("drag-over");
    }
  }

  function endSectionDrag(event) {
    const drag = state.draggedSection;
    if (!drag || drag.pointerId !== event.pointerId) return;
    if (drag.active) persistSectionOrder();
    drag.card.classList.remove("dragging");
    document.querySelectorAll(".drag-over").forEach((node) => node.classList.remove("drag-over"));
    state.draggedSection = null;
    try { drag.card.querySelector(".section-header")?.releasePointerCapture?.(event.pointerId); } catch (_) {}
  }

  function persistSectionOrder() {
    if (!["players", "maps", "actors", "other", "mod_settings"].includes(state.page)) return;
    state.config.section_order ||= {};
    const hidden = new Set(state.config.hidden_sections || []);
    const full = normalizedSectionOrder(state.page);
    const fixed = new Set(["SEMOD_Plugins"]);
    const expectedVisible = full.filter((id) => !hidden.has(id) && !fixed.has(id));
    const visible = [...$("pageRoot").querySelectorAll(":scope > .section-card[data-section-id]:not([data-section-fixed])")]
      .map((card) => card.dataset.sectionId)
      .filter((id, index, values) => expectedVisible.includes(id) && values.indexOf(id) === index);
    expectedVisible.forEach((id) => { if (!visible.includes(id)) visible.push(id); });
    let index = 0;
    state.config.section_order[state.page] = full.map((id) => hidden.has(id) || fixed.has(id) ? id : visible[index++]);
    saveConfig();
  }

  function defaultSectionIds(page) {
    const ids = (state.layout?.pages?.[page] || []).map((section) => section.id);
    const extras = {
      players: ["SEMOD_Music"],
      actors: ["SEMOD_DriveVehicles"],
      other: ["SEMOD_Debug", "SEMOD_SECOMMAND", "SEMOD_Plugins"],
    }[page] || [];
    extras.forEach((id) => { if (!ids.includes(id)) ids.push(id); });
    return ids;
  }

  function normalizedSectionOrder(page) {
    const defaults = defaultSectionIds(page);
    const allowed = new Set(defaults);
    const configured = Array.isArray(state.config.section_order?.[page]) ? state.config.section_order[page] : [];
    const fixedFooter = page === "other" ? "SEMOD_Plugins" : "";
    const result = configured.filter((id, index) => allowed.has(id) && id !== fixedFooter && configured.indexOf(id) === index);
    defaults.forEach((id) => { if (id !== fixedFooter && !result.includes(id)) result.push(id); });

    if (fixedFooter && allowed.has(fixedFooter)) result.push(fixedFooter);
    return result;
  }

  function sortedSections(page) {
    const sections = [...(state.layout?.pages?.[page] || [])];
    const order = state.config.section_order?.[page] || [];
    return sections.sort((a, b) => {
      const ai = order.indexOf(a.id), bi = order.indexOf(b.id);
      return (ai < 0 ? 10000 + sections.indexOf(a) : ai) - (bi < 0 ? 10000 + sections.indexOf(b) : bi);
    });
  }

  function hideSection(sectionId) {
    state.config.hidden_sections ||= [];
    if (!state.config.hidden_sections.includes(sectionId)) state.config.hidden_sections.push(sectionId);
    saveConfig();
    renderPage();
  }

  function addPin(type, id) {
    state.config.pinned_items ||= [];
    if (!state.config.pinned_items.some((item) => item.type === type && item.id === id)) {
      state.config.pinned_items.push({ type, id });
      saveConfig();
      showToast("已固定到主页");
    }
  }

  function removePin(type, id) {
    state.config.pinned_items = (state.config.pinned_items || []).filter((item) => !(item.type === type && item.id === id));
    saveConfig();
    if (state.page === "home") renderPage();
  }

  function renderFeaturePage(page) {
    const hidden = new Set(state.config.hidden_sections || []);
    const sections = new Map((state.layout?.pages?.[page] || []).map((section) => [section.id, section]));
    const factories = {
      SEMOD_ServerBrowser: createServerSection,
      SEMOD_Music: createMusicSection,
      SEMOD_DriveVehicles: createVehicleSection,
      SEMOD_Debug: createDebugSection,
      SEMOD_SECOMMAND: createSecommandSection,
      SEMOD_Plugins: createPluginSection,
    };
    normalizedSectionOrder(page).filter((id) => id === "SEMOD_Plugins" || !hidden.has(id)).forEach((id) => {
      const factory = factories[id];
      const section = sections.get(id);
      if (factory) $("pageRoot").append(factory());
      else if (section) $("pageRoot").append(createSectionCard(section));
    });
  }

  function updatePlayerSelect() {
    const select = $("playerSelect");
    const previous = Number(select.value || 0);
    select.replaceChildren();
    if (!state.players.length) {
      const empty = create("option", "", state.connected ? "暂无玩家" : "连接 DLL 后加载玩家");
      empty.value = "0";
      select.append(empty);
      return;
    }
    state.players.forEach((player) => {
      const option = create("option", "", `${player.name || "Player"}${player.is_local ? translateText("（自己）") : ""}  | ${player.steam_name || player.steam_id || "未知身份"} | PlayerIndex: ${player.player_index}`);
      option.value = String(player.player_index);
      option.dataset.runtimeValue = "true";
      select.append(option);
    });
    if (state.players.some((item) => Number(item.player_index) === previous)) select.value = String(previous);
  }

  async function refreshPlayers() {
    if (!state.connected) return;
    try {
      const previousSelection = Number(playerPayload().player_index);
      const data = await callNative("system.get_player_list", {}, true);
      const names = data?.player_names || data?.names || [];
      const count = Math.max(names.length, data?.players?.length || 0);
      state.allPlayers = data?.players || Array.from({ length: count }, (_, i) => ({
        name: names[i] || `Player ${i}`, steam_id: data?.steam_ids?.[i] || "", steam_name: data?.steam_names?.[i] || "",
        is_local: Boolean(data?.is_local?.[i]), player_index: Number(data?.player_indices?.[i] ?? i),
      }));
      state.allPlayers = state.allPlayers.map((item, i) => ({ ...item, player_index: Number(item.player_index ?? item.index ?? i) }));
      filterPlayers();
      if (Number(playerPayload().player_index) !== previousSelection) state.playerSelectionRevision += 1;
      refreshMusicTargets();
      document.querySelector("[data-vehicle-status]")?.renderVehiclePlayers?.();
      updateRuntimeCard();
    } catch (_) {}
  }

  function filterPlayers() {
    const query = $("playerSearch").value.trim().toLocaleLowerCase();
    state.players = query ? state.allPlayers.filter((player) => `${player.name} ${player.steam_name} ${player.steam_id}`.toLocaleLowerCase().includes(query)) : [...state.allPlayers];
    updatePlayerSelect();
  }

  function createExpandableSpecial(id, title, body, { allowHide = true, allowReorder = true, fixedPosition = "" } = {}) {
    const section = { id, title };
    const card = create("article", `section-card ${sectionCollapsed(id) ? "collapsed" : ""}`);
    card.dataset.sectionId = id;
    if (fixedPosition) card.dataset.sectionFixed = fixedPosition;
    const header = create("header", "section-header");
    const collapse = button("▼", "fluent-button icon-only section-toggle", () => {
      card.classList.toggle("collapsed");
      state.config.collapsed_sections ||= {};
      state.config.collapsed_sections[id] = card.classList.contains("collapsed");
      saveConfig();
    });
    header.append(collapse, create("span", "section-drag", allowReorder ? "↕" : ""), create("span", "section-title", title));
    if (allowHide) {
      const hide = button("⊘", "fluent-button icon-only", () => hideSection(id));
      hide.title = "隐藏功能类";
      header.append(hide);
    }
    const content = create("div", "section-body special-content");
    content.append(body);
    card.append(header, content);
    if (allowReorder) bindSectionDrag(card);
    return card;
  }

  function specialInput(type, placeholder, className = "form-grow") {
    const input = create("input", `fluent-input ${className} game-control`);
    input.type = type;
    input.placeholder = placeholder;
    return input;
  }

  function specialButton(label, command, params, output = null) {
    const node = button(label, "fluent-button game-control");
    node.disabled = !state.connected;
    if (!command) return node;
    node.addEventListener("click", async () => {
      const payload = typeof params === "function" ? params() : (params || {});
      try {
        const result = await callNative(command, payload);
        if (output) output.textContent = JSON.stringify(result, null, 2);
        showToast(`${label}：执行成功`);
      } catch (_) {}
    });
    return node;
  }

  function musicPlayerIdentity(player) {
    return [player?.steam_id || "", player?.steam_name || "", player?.name || ""].map(String).join("\u0001");
  }

  function selectedMusicIndices(root) {
    const select = root?.querySelector(".music-targets");
    const values = select ? [...select.selectedOptions].map((option) => Number(option.value)).filter(Number.isFinite) : [];
    if (!values.length) values.push(Number(playerPayload().player_index));
    return [...new Set(values.filter((value) => value >= 0))];
  }

  function refreshMusicTargets(root = document.querySelector("[data-music-status]")) {
    const select = root?.querySelector(".music-targets");
    if (!select) return;
    const remembered = new Set(state.specialState.musicSelectedIdentities || []);
    [...select.selectedOptions].forEach((option) => { if (option.dataset.identity) remembered.add(option.dataset.identity); });
    select.replaceChildren();
    let restored = false;
    state.allPlayers.forEach((player) => {
      const index = Number(player.player_index ?? player.index ?? -1);
      if (index < 0) return;
      const name = String(player.steam_name || player.name || player.steam_id || `Player ${index}`);
      const option = create("option", "", `${name}${player.is_local ? translateText("（自己）") : ""}`);
      option.value = String(index);
      option.dataset.identity = musicPlayerIdentity(player);
      option.dataset.runtimeValue = "true";
      option.selected = remembered.has(option.dataset.identity);
      restored ||= option.selected;
      select.append(option);
    });
    if (!restored) {
      const global = [...select.options].find((option) => Number(option.value) === Number(playerPayload().player_index));
      if (global) global.selected = true;
    }
    state.specialState.musicSelectedIdentities = [...select.selectedOptions].map((option) => option.dataset.identity).filter(Boolean);
    renderMusicState(root);
  }

  function renderMusicState(root = document.querySelector("[data-music-status]")) {
    if (!root) return;
    const data = state.specialState.musicState || {};
    const enabled = Object.prototype.hasOwnProperty.call(data, "enabled") ? Boolean(data.enabled) : Boolean(state.config.music_enabled);
    const preparing = Boolean(data.preparing);
    const ready = Boolean(data.ready);
    const playing = Boolean(data.playing);
    const encoderReady = Boolean(data.encoder_ready);
    const duration = Math.max(0, Number(data.duration_seconds || 0));
    const rawPosition = Object.prototype.hasOwnProperty.call(data, "position_seconds") ? Number(data.position_seconds || 0) : Number(data.current_segment || 0) * .02;
    const position = Math.max(0, Math.min(rawPosition, duration));
    const preparedPath = String(data.prepared_path || "");
    if (preparedPath) state.specialState.musicSourcePath = preparedPath;
    const sourcePath = String(data.original_path || state.specialState.musicSourcePath || "");
    const currentName = sourcePath.split(/[\\/]/).pop() || "—";
    const enable = root.querySelector(".music-enable");
    const path = root.querySelector(".music-path");
    const seek = root.querySelector(".music-seek");
    const time = root.querySelector(".music-time");
    const track = root.querySelector(".music-track");
    const status = root.querySelector(".music-state-text");
    if (enable) enable.checked = enabled;
    if (path && state.specialState.musicSourcePath) path.value = state.specialState.musicSourcePath;
    if (track) track.textContent = `当前歌曲：${currentName}`;
    if (seek) {
      seek.max = String(Math.max(0, Math.round(duration * 1000)));
      if (seek.dataset.dragging !== "1") seek.value = String(Math.max(0, Math.round(position * 1000)));
    }
    if (time && seek?.dataset.dragging !== "1") time.textContent = `${formatTime(position)} / ${formatTime(duration)}`;
    let statusText = "请选择音频文件";
    if (data.error) statusText = `音乐操作失败：${String(data.error)}`;
    else if (enabled && !encoderReady) statusText = "正在启用音频…";
    else if (preparing) statusText = "正在准备音频…";
    else if (playing) statusText = "正在播放";
    else if (ready) {
      statusText = `音频已就绪 · ${formatTime(duration)}`;
    } else if (enabled && encoderReady) statusText = "音频已启用";
    if (status) status.textContent = statusText;

    const selected = root.querySelector(".music-targets");
    const target = root.querySelector(".music-target-label");
    if (target) {
      const names = selected ? [...selected.selectedOptions].map((option) => option.textContent) : [];
      target.textContent = names.length === 0 ? `当前选中玩家：${state.players.find((player) => Number(player.player_index) === Number(playerPayload().player_index))?.name || "—"}`
        : names.length === 1 ? `当前选中玩家：${names[0]}` : `当前选中玩家：${names.slice(0, 3).join("、")}${names.length > 3 ? ` 等 ${names.length} 人` : ""}`;
    }
    const proReady = state.connected;
    const canPlay = proReady && enabled && encoderReady && ready && !preparing;
    const choose = root.querySelector(".music-choose");
    const playSelected = root.querySelector(".music-play-selected");
    const playAll = root.querySelector(".music-play-all");
    const stop = root.querySelector(".music-stop");
    if (enable) enable.disabled = !proReady;
    if (choose) choose.disabled = !proReady || preparing;
    if (playSelected) playSelected.disabled = !canPlay || !selectedMusicIndices(root).length;
    if (playAll) playAll.disabled = !canPlay;
    if (stop) stop.disabled = !proReady || !playing;
    if (seek) seek.disabled = !proReady || !ready || preparing;
  }

  function createMusicSection() {
    const root = create("div", "legacy-vertical");
    root.dataset.musicStatus = "1";
    root.append(create("strong", "", "音频播放"));
    const enableLabel = create("label", "check-control");
    const enable = create("input", "game-control music-enable");
    enable.type = "checkbox"; enable.checked = Boolean(state.config.music_enabled);
    enable.addEventListener("change", async () => {
      state.config.music_enabled = enable.checked;
      state.config.music = { ...(state.config.music || {}), enabled: enable.checked };
      saveConfig();
      state.specialState.musicState = { ...(state.specialState.musicState || {}), enabled: enable.checked };
      renderMusicState(root);
      try { await callNative("music.set_enabled", { enabled: enable.checked }); }
      catch (_) {}
      window.setTimeout(() => callNative("music.get_state", {}, true).then((data) => applySpecialState("music.get_state", data)).catch(() => {}), 60);
    });
    enableLabel.append(enable, create("span", "", "启用"));
    root.append(enableLabel);
    root.append(create("p", "help-text", "支持 MP3/WAV。"));
    const fileRow = create("div", "form-row");
    const path = specialInput("text", "请选择 MP3 或 WAV 音频文件");
    path.classList.add("music-path"); path.readOnly = true;
    path.value = String(state.specialState.musicSourcePath || "");
    const choose = button("选择文件", "fluent-button game-control music-choose"); choose.addEventListener("click", async () => {
      if (!state.connected) return showToast("请先连接 DLL", "warning");
      const selected = await invoke("pick_file", { kind: "audio" }).catch(() => null);
      if (!selected) return;
      state.specialState.musicSourcePath = selected;
      state.specialState.musicState = { ...(state.specialState.musicState || {}), preparing: true, ready: false, playing: false, original_path: selected, prepared_path: "", duration_seconds: 0, position_seconds: 0, segment_count: 0, current_segment: 0 };
      path.value = selected;
      renderMusicState(root);
      try { await callNative("music.prepare", { path: selected }); }
      catch (_) {}
      window.setTimeout(() => callNative("music.get_state", {}, true).then((data) => applySpecialState("music.get_state", data)).catch(() => {}), 60);
    });
    fileRow.append(path, choose); root.append(fileRow);
    const track = create("div", "status-line music-track", "当前歌曲：—");
    const seekRow = create("div", "form-row");
    const seek = create("input", "game-control music-seek"); seek.type = "range"; seek.min = "0"; seek.max = "0"; seek.value = "0"; seek.step = "1000"; const time = create("span", "music-time", "00:00 / 00:00");
    seek.addEventListener("pointerdown", () => { seek.dataset.dragging = "1"; });
    seek.addEventListener("input", () => { time.textContent = `${formatTime(Number(seek.value) / 1000)} / ${formatTime(Number(seek.max) / 1000)}`; });
    seek.addEventListener("change", async () => {
      seek.dataset.dragging = "0";
      if (!state.specialState.musicState?.ready) return renderMusicState(root);
      try { await callNative("music.seek", { position_seconds: Number(seek.value) / 1000 }); }
      catch (_) {}
      window.setTimeout(() => callNative("music.get_state", {}, true).then((data) => applySpecialState("music.get_state", data)).catch(() => {}), 60);
    });
    seek.addEventListener("pointercancel", () => { seek.dataset.dragging = "0"; renderMusicState(root); });
    seekRow.append(seek, time); root.append(track, seekRow, create("p", "help-text", "拖动进度条并松开即可跳转。"));
    const targets = create("select", "fluent-select game-control music-targets"); targets.multiple = true; targets.size = 4; targets.addEventListener("change", () => { state.specialState.musicSelectedIdentities = [...targets.selectedOptions].map((option) => option.dataset.identity).filter(Boolean); renderMusicState(root); });
    root.append(create("p", "help-text", "音乐目标玩家（支持 Ctrl/Shift 多选；未手动选择时跟随全局当前玩家）"), targets);
    const excludeLabel = create("label", "check-control");
    const exclude = create("input", "game-control music-exclude-self"); exclude.type = "checkbox"; exclude.checked = state.config.music?.exclude_self !== false;
    exclude.addEventListener("change", () => { state.config.music = { ...(state.config.music || {}), exclude_self: exclude.checked }; saveConfig(); });
    excludeLabel.append(exclude, create("span", "", "全体播放时排除自己")); root.append(excludeLabel);
    const actions = create("div", "form-row");
    const playSelected = button("给选中玩家播放", "fluent-button primary game-control music-play-selected"); const playAll = button("给所有玩家播放", "fluent-button primary game-control music-play-all"); const stop = button("停止播放", "fluent-button game-control music-stop"); const musicAction = async (command, params) => { try { await callNative(command, params); } catch (_) {} window.setTimeout(() => callNative("music.get_state", {}, true).then((data) => applySpecialState("music.get_state", data)).catch(() => {}), 60); };
    playSelected.addEventListener("click", () => musicAction("music.play_selected", { player_indices: selectedMusicIndices(root), exclude_self: false }));
    playAll.addEventListener("click", () => musicAction("music.play_all", { exclude_self: exclude.checked }));
    stop.addEventListener("click", () => musicAction("music.stop", {}));
    actions.append(playSelected, playAll, stop); root.append(actions, create("div", "status-line music-target-label", "当前选中玩家：—"), create("div", "status-line music-state-text", "请选择音频文件"));
    refreshMusicTargets(root);
    return createExpandableSpecial("SEMOD_Music", "音频", root);
  }

  function createVehicleSection() {
    const root = create("div", "legacy-vertical");
    root.dataset.vehicleStatus = "1";
    const vehicleState = state.specialState.vehicleState ||= { located: false, location: null, rotation: null, vehicles: [] };
    root.append(create("p", "help-text", "先定位再放置车辆。按钮1进入驾驶座，按钮2进入副驾驶座。"));
    const locateRow = create("div", "form-row");
    const locate = button("定位到选中玩家", "fluent-button game-control");
    setAuthoredTooltip(locate, "直接使用 Actor 页面顶部当前选中玩家的实际 Actor 位置与朝向作为车辆放置位置");
    const placeNow = button("放置车辆", "fluent-button primary game-control"); placeNow.disabled = true;
    locateRow.append(locate, placeNow);
    const locationStatus = create("span", "status-line", "尚未定位放置位置");
    root.append(locateRow, locationStatus, create("strong", "", "驾驶权限"));

    const checkbox = (text, tooltip = "") => {
      const label = create("label", "check-control");
      const input = create("input", "game-control"); input.type = "checkbox"; label.append(input, create("span", "", text));
      if (tooltip) setAuthoredTooltip(label, tooltip, true);
      return { label, input };
    };
    const flags = create("div", "form-row");
    const hostOnlyControl = checkbox("仅房主可驾驶");
    const selectedOnlyControl = checkbox("仅指定房员可驾驶");
    const hostOnly = hostOnlyControl.input, selectedOnly = selectedOnlyControl.input;
    flags.append(hostOnlyControl.label, selectedOnlyControl.label);
    root.append(flags);

    const doorRow = create("div", "form-row");
    const noDoorControl = checkbox("禁止副驾驶操作车门", "勾选后，本次放置车辆的副驾驶玩家不能使用后门按钮；驾驶员和其他玩家的现有车门按钮行为不变");
    const noDoor = noDoorControl.input;
    doorRow.append(noDoorControl.label);
    root.append(doorRow);

    const memberRow = create("div", "form-row");
    memberRow.append(create("span", "", "指定房员:"));
    const member = create("select", "fluent-select form-medium game-control"); memberRow.append(member);
    root.append(memberRow, create("strong", "", "驾驶物理"));

    const numberInput = (value, minimum, maximum, step, tooltip = "") => {
      const input = specialInput("number", "", "form-small");
      input.value = String(value); input.min = String(minimum); input.max = String(maximum); input.step = String(step); if (tooltip) setAuthoredTooltip(input, tooltip);
      return input;
    };
    const limitRow = create("div", "form-row");
    const limitControl = checkbox("开启限速");
    const limitOn = limitControl.input;
    const limit = numberInput(60, 5, 300, 1);
    limitRow.append(limitControl.label, limit, create("span", "", "km/h"));
    root.append(limitRow);

    const tuneRow = create("div", "form-row");
    const accel = numberInput(14, 1, 100, .5);
    const decel = numberInput(20, 1, 150, .5);
    tuneRow.append(create("span", "", "加速度:"), accel, create("span", "", "km/h/s"), create("span", "", "减速度:"), decel, create("span", "", "km/h/s"));
    root.append(tuneRow);

    const frictionRow = create("div", "form-row");
    const friction = numberInput(.18, 0, 5, .01, "摩擦力默认 0.18。调低更容易打滑，调高增加抓地力。");
    frictionRow.append(create("span", "", "摩擦力:"), friction, create("span", "help-text", "默认 0.18"));
    root.append(frictionRow);

    const vehicleList = create("select", "fluent-select form-grow game-control"); const placeParams = () => ({ host_only: hostOnly.checked, selected_only: selectedOnly.checked, selected_player_index: Number(member.value || -1), selected_steam_id: member.selectedOptions[0]?.dataset.steamId || "", limit_enabled: limitOn.checked, speed_limit_kmh: Number(limit.value), acceleration_kmh_s: Number(accel.value), deceleration_kmh_s: Number(decel.value), friction: Number(friction.value), passenger_can_operate_door: !noDoor.checked });
    const actions = create("div", "form-row");
    const remove = button("销毁选中车辆", "fluent-button game-control"); const destroyAll = button("销毁全部生成车辆", "fluent-button game-control"); setAuthoredTooltip(remove, "销毁选中的车辆及附属按钮");
    setAuthoredTooltip(destroyAll, "销毁本功能当前生成并管理的全部车辆及其附属按钮");
    actions.append(vehicleList, remove, destroyAll);
    root.append(create("strong", "", "已放置车辆"), actions);
    const operationStatus = create("span", "status-line", "未放置车辆");
    root.append(operationStatus);

    const busy = { locate: false, place: false, destroy: false };
    root.renderVehiclePlayers = () => {
      const previousIndex = Number(member.value);
      const previousSteamId = member.selectedOptions[0]?.dataset.steamId || "";
      member.replaceChildren();
      let target = -1;
      state.allPlayers.forEach((player, index) => {
        const name = `${player.name || player.steam_name || "Player"}${player.is_local ? "（房主）" : ""}`;
        const option = create("option", "", name);
        option.value = String(player.player_index);
        option.dataset.steamId = player.steam_id || "";
        option.dataset.runtimeValue = "true";
        member.append(option);
        if ((previousSteamId && option.dataset.steamId === previousSteamId) || (!previousSteamId && Number(player.player_index) === previousIndex)) target = index;
      });
      if (target >= 0) member.selectedIndex = target;
    };
    root.syncAvailability = () => {
      const entitled = state.connected;
      locate.dataset.conditionDisabled = busy.locate ? "true" : "false";
      placeNow.dataset.conditionDisabled = busy.place || !vehicleState.located ? "true" : "false";
      limit.dataset.conditionDisabled = !limitOn.checked ? "true" : "false";
      const hasVehicles = Array.isArray(vehicleState.vehicles) && vehicleState.vehicles.length > 0;
      remove.dataset.conditionDisabled = busy.destroy || !hasVehicles ? "true" : "false";
      destroyAll.dataset.conditionDisabled = busy.destroy || !hasVehicles ? "true" : "false";
      [locate, placeNow, hostOnly, selectedOnly, noDoor, member, limitOn, limit, accel, decel, friction, vehicleList, remove, destroyAll]
        .forEach((control) => updateGameControlAvailability(control, state.connected));
      memberRow.hidden = !selectedOnly.checked;
      if (!entitled) memberRow.hidden = !selectedOnly.checked;
    };
    root.renderVehicleState = (data = {}, message = "") => {
      if (typeof data.located === "boolean") vehicleState.located = data.located;
      if (data.location && typeof data.location === "object") vehicleState.location = { ...data.location };
      if (data.rotation && typeof data.rotation === "object") vehicleState.rotation = { ...data.rotation };
      if (Array.isArray(data.vehicles)) vehicleState.vehicles = data.vehicles.filter((item) => item && typeof item === "object").map((item) => ({ ...item }));
      const location = vehicleState.location || {};
      const rotation = vehicleState.rotation || {};
      locationStatus.textContent = vehicleState.located
        ? `放置位置: X=${Number(location.x || 0).toFixed(1)} Y=${Number(location.y || 0).toFixed(1)} Z=${Number(location.z || 0).toFixed(1)} · Yaw=${Number(rotation.yaw || 0).toFixed(1)}`
        : "尚未定位放置位置";
      const previous = Number(vehicleList.value);
      vehicleList.replaceChildren();
      vehicleState.vehicles.forEach((vehicle) => {
        const id = Number(vehicle.id ?? vehicle.vehicle_id ?? 0);
        const driver = String(vehicle.driver_name || "无人驾驶");
        const passenger = String(vehicle.passenger_name || "无副驾驶");
        const gear = String(vehicle.gear || "N");
        const speed = Number(vehicle.speed_kmh || 0);
        const option = create("option", "", `#${id} · 驾驶:${driver} · 副驾:${passenger} · 挡位:${gear} · ${speed.toFixed(1)} km/h`);
        option.value = String(id);
        option.dataset.runtimeValue = "true";
        vehicleList.append(option);
      });
      if (vehicleState.vehicles.some((vehicle) => Number(vehicle.id ?? vehicle.vehicle_id) === previous)) vehicleList.value = String(previous);
      const driving = vehicleState.vehicles.filter((vehicle) => vehicle.driver_name).length;
      const passengers = vehicleState.vehicles.filter((vehicle) => vehicle.passenger_name).length;
      operationStatus.textContent = message || (vehicleState.vehicles.length
        ? `车辆数量: ${vehicleState.vehicles.length} · 正在驾驶: ${driving} · 副驾驶: ${passengers}`
        : "未放置车辆");
      root.syncAvailability();
    };

    hostOnly.addEventListener("change", () => { if (hostOnly.checked) selectedOnly.checked = false; root.syncAvailability(); });
    selectedOnly.addEventListener("change", () => { if (selectedOnly.checked) hostOnly.checked = false; root.syncAvailability(); });
    limitOn.addEventListener("change", root.syncAvailability);
    locate.addEventListener("click", async () => {
      if (!state.connected) return showToast("请先连接 DLL", "warning");
      busy.locate = true; root.syncAvailability();
      try {
        const result = await callNative("vehicle.drive.locate", { player_index: playerPayload().player_index });
        root.renderVehicleState(result || {});
      } finally { busy.locate = false; root.syncAvailability(); }
    });
    placeNow.addEventListener("click", async () => {
      if (!vehicleState.located) return showToast("请先定位放置位置", "warning");
      if (selectedOnly.checked && member.selectedIndex < 0) return showToast("请选择允许驾驶的房员", "warning");
      busy.place = true; root.syncAvailability();
      try {
        const result = await callNative("vehicle.drive.place", placeParams(), false);
        root.renderVehicleState(result || {}, "车辆已放置；按钮1=驾驶座，按钮2=副驾驶座，后门按钮和挂挡按钮会持续跟随车辆；挂挡默认N，仅驾驶员可操作。");
      } finally { busy.place = false; root.syncAvailability(); }
    });
    remove.addEventListener("click", async () => {
      if (!vehicleList.value) return;
      busy.destroy = true; root.syncAvailability();
      try {
        const result = await callNative("vehicle.drive.destroy", { vehicle_id: Number(vehicleList.value) }, false);
        root.renderVehicleState(result || {}, "车辆及其附属按钮已销毁");
      } finally { busy.destroy = false; root.syncAvailability(); }
    });
    destroyAll.addEventListener("click", async () => {
      busy.destroy = true; root.syncAvailability();
      try {
        const result = await callNative("vehicle.drive.destroy_all", {}, false);
        root.renderVehicleState(result || {}, `已销毁全部生成车辆，共 ${Number(result?.destroyed_count || 0)} 辆`);
      } finally { busy.destroy = false; root.syncAvailability(); }
    });
    root.renderVehiclePlayers();
    root.renderVehicleState(vehicleState);
    return createExpandableSpecial("SEMOD_DriveVehicles", "驾驶车辆", root);
  }

  function createServerSection() {
    const root = create("div", "legacy-vertical");
    const tabs = create("div", "segmented");
    const steam = button("Steam", "segment active"), eos = button("EOS", "segment");
    tabs.append(steam, eos); root.append(tabs);
    let backend = state.serverBackend === "eos" ? "eos" : "steam";
    steam.classList.toggle("active", backend === "steam");
    eos.classList.toggle("active", backend === "eos");
    const status = create("div", "status-line", "Steam 服务器列表");
    const results = create("select", "fluent-select server-list game-control");
    results.size = 10;
    const details = create("div", "output-panel server-details", "选择服务器查看详细信息");
    const serverIdentity = (entry) => String(entry?.session_id || entry?.lobby_id || entry?.id || "");
    const serverRowsSignature = (data, servers) => JSON.stringify({
      backend,
      searching: Boolean(data?.searching),
      error: String(data?.error || ""),
      rows: servers.map((entry, index) => [
        serverIdentity(entry) || `#${index}`,
        String(entry?.lobby_name || entry?.name || ""),
        Number(entry?.current_players ?? entry?.member_count ?? 0),
        Number(entry?.max_players ?? entry?.member_limit ?? 0),
        Number(entry?.ping_ms),
        entry?.join_allowed !== false,
        String(entry?.owner_name || ""),
        String(entry?.owner_id || entry?.owner_steam_id || ""),
        String(entry?.lobby_code || entry?.code || ""),
        Boolean(entry?.private === true || entry?.is_private === true),
        entry?.crossplay !== false && entry?.allow_crossplay !== false,
      ]),
    });
    const showServerDetails = (entry) => {
      details.replaceChildren();
      if (!entry) {
        details.textContent = "选择服务器查看详细信息";
        return;
      }
      const current = Number(entry.current_players ?? entry.member_count ?? 0);
      const maximum = Number(entry.max_players ?? entry.member_limit ?? 0);
      const ping = Number(entry.ping_ms);
      const owner = String(entry.owner_name || "—");
      const ownerId = String(entry.owner_id || entry.owner_steam_id || "—");
      const sessionId = serverIdentity(entry) || "—";
      const fields = [
        ["名称", String(entry.lobby_name || entry.name || "未命名服务器")],
        ["房主", `${owner} · ID：${ownerId}`],
        ["人数", `${current}/${maximum > 0 ? maximum : "?"}`],
        ["平台", String(entry.platform || backend.toUpperCase())],
        ["Ping", Number.isFinite(ping) && ping >= 0 ? `${ping} ms` : "—"],
        ["允许加入", entry.join_allowed === false ? "否" : "是"],
        [backend === "eos" ? "Lobby ID" : "Session ID", sessionId],
        ["Lobby Code", String(entry.lobby_code || entry.code || "—")],
        ["私有房间", entry.private === true || entry.is_private === true ? "是" : "否"],
        ["跨平台", entry.crossplay === false || entry.allow_crossplay === false ? "否" : "是"],
      ];
      if (backend === "eos") {
        fields.push(["EOS Session ID", String(entry.eos_session_id || "—")]);
        fields.push(["Base Session ID", String(entry.base_session_id || "—")]);
      }
      const grid = create("dl", "server-detail-grid");
      fields.forEach(([label, value]) => {
        grid.append(create("dt", "", label), create("dd", ["名称", "房主", "Lobby ID", "Session ID", "Lobby Code", "EOS Session ID", "Base Session ID"].includes(label) ? "raw-runtime" : "", value));
      });
      details.append(grid);
    };
    const renderRows = () => {
      const data = state.serverData[backend] || {};
      const servers = Array.isArray(data.servers) ? data.servers : [];
      const signature = serverRowsSignature(data, servers);
      const previousIdentity = results.selectedOptions[0]?.dataset.session
        || state.specialState.serverSelection?.[backend]
        || "";
      const previousIndex = results.selectedIndex;
      const previousScrollTop = results.scrollTop;
      if (results.dataset.rowsSignature === signature) {
        const current = servers[Number(results.value)];
        if (current) showServerDetails(current);
        return;
      }
      if (!servers.length) {
        while (results.options.length > 1) results.remove(results.options.length - 1);
        const empty = results.options[0] || create("option");
        if (!empty.isConnected) results.append(empty);
        empty.textContent = data.searching ? "正在搜索服务器…" : "没有搜索到服务器";
        empty.value = "";
        empty.disabled = true;
        delete empty.dataset.session;
        delete empty.dataset.runtimeValue;
        details.textContent = data.error || "点击“搜索服务器”获取列表";
      } else {
        while (results.options.length > servers.length) results.remove(results.options.length - 1);
        while (results.options.length < servers.length) results.append(create("option"));
        servers.forEach((entry, index) => {
          const current = Number(entry.current_players ?? entry.member_count ?? 0);
          const maximum = Number(entry.max_players ?? entry.member_limit ?? 0);
          const ping = Number(entry.ping_ms);
          const nameText = String(entry.lobby_name || entry.name || "未命名服务器");
          const option = results.options[index];
          option.textContent = `${nameText}    ${current}/${maximum || "?"} ${translateText("人")}${Number.isFinite(ping) && ping >= 0 ? `    ${ping} ms` : ""}`;
          option.value = String(index);
          option.disabled = false;
          option.dataset.session = serverIdentity(entry);
          option.dataset.runtimeValue = "true";
        });
        const preserved = previousIdentity
          ? [...results.options].findIndex((option) => option.dataset.session === previousIdentity)
          : -1;
        const nextIndex = preserved >= 0 ? preserved : Math.max(0, Math.min(previousIndex, servers.length - 1));
        if (results.selectedIndex !== nextIndex) results.selectedIndex = nextIndex;
        results.dispatchEvent(new Event("change"));
      }
      results.dataset.rowsSignature = signature;
      // Reconcile option nodes in place so WebView2 keeps the native list
      // viewport. Restore after layout too for result-count changes.
      results.scrollTop = previousScrollTop;
      window.requestAnimationFrame(() => {
        if (results.dataset.rowsSignature === signature) results.scrollTop = previousScrollTop;
      });
    };
    const setBackend = (value) => {
      backend = value;
      state.serverBackend = value;
      root.dataset.serverBackend = value;
      steam.classList.toggle("active", value === "steam");
      eos.classList.toggle("active", value === "eos");
      if (typeof loadFilters === "function") loadFilters();
      if (typeof eosAdmin !== "undefined") eosAdmin.hidden = value !== "eos";
      renderRows();
      if (value === "eos" && typeof renderManaged === "function") renderManaged();
      if (state.connected) callNative("server.get_state", { backend: value }, true).then((data) => applySpecialState("server.get_state", data)).catch(() => {});
    };
    steam.addEventListener("click", () => setBackend("steam"));
    eos.addEventListener("click", () => setBackend("eos"));
    const filters = create("div", "form-row");
    const name = specialInput("text", "Lobby 名称…", "form-medium"); const min = specialInput("number", "最大玩家人数最小值", "form-small"); min.min = "0"; min.max = "2147483647"; const max = specialInput("number", "最大玩家人数最大值", "form-small"); max.min = "0"; max.max = "2147483647"; const count = specialInput("number", "最大搜索结果数", "form-small"); count.min = "1"; const backendFilters = (value) => {
      state.config.server_browser ||= { filters: { steam: {}, eos: {} } };
      state.config.server_browser.filters ||= { steam: {}, eos: {} };
      state.config.server_browser.filters[value] ||= {};
      return state.config.server_browser.filters[value];
    };
    const loadFilters = () => {
      const values = backendFilters(backend);
      name.value = String(values.name || "");
      min.value = String(Math.max(0, Number(values.min_max_players || 0)));
      max.value = String(Math.max(0, Number(values.max_max_players || 0)));
      count.max = backend === "steam" ? "9999" : "200";
      count.value = String(Math.max(1, Math.min(Number(count.max), Number(values.max_results || (backend === "steam" ? 999 : 200)))));
    };
    const persistFilters = () => {
      Object.assign(backendFilters(backend), {
        name: name.value,
        min_max_players: Math.max(0, Number(min.value || 0)),
        max_max_players: Math.max(0, Number(max.value || 0)),
        max_results: Math.max(1, Number(count.value || 1)),
      });
      saveConfig();
    };
    [name, min, max, count].forEach((input) => input.addEventListener("change", persistFilters));
    const searchButton = specialButton("搜索服务器", "", null, null, 3);
    searchButton.addEventListener("click", async () => {
      if (!state.connected) return showToast("请先连接 DLL", "warning");
      searchButton.disabled = true;
      status.textContent = `${backend.toUpperCase()} 正在搜索服务器…`;
      state.serverData[backend] = { ...(state.serverData[backend] || {}), searching: true, servers: [] };
      renderRows();
      try {
        await callNative("server.search", { backend, max_results: Number(count.value), filter_name: name.value.trim(), min_max_players: Number(min.value), max_max_players: Number(max.value) });
        schedulePageRuntimeRefresh(false, 160);
      } catch (_) {} finally { searchButton.disabled = false; }
    });
    filters.append(name, min, max, count, searchButton);
    loadFilters();
    root.append(filters, create("p", "help-text", "选择 Steam 或 EOS 后点击搜索，选中结果即可加入。"), status, results, details);
    const join = create("div", "form-row"); const session = specialInput("text", "Session / Lobby ID"); const joinButton = specialButton("加入选中服务器", "", null, null, 3);
    results.addEventListener("change", () => {
      const data = state.serverData[backend] || {};
      const entry = Array.isArray(data.servers) ? data.servers[Number(results.value)] : null;
      if (!entry) return;
      const sessionId = String(entry.session_id || entry.lobby_id || entry.id || "");
      state.specialState.serverSelection ||= {};
      state.specialState.serverSelection[backend] = sessionId;
      session.value = sessionId;
      showServerDetails(entry);
      joinButton.disabled = entry.join_allowed === false || !sessionId;
    });
    joinButton.addEventListener("click", async () => {
      const sessionId = session.value.trim();
      if (!sessionId) return showToast("请先从列表选择服务器", "warning");
      try { await callNative("server.join", { backend, session_id: sessionId }); status.textContent = `${backend.toUpperCase()} 正在加入服务器…`; schedulePageRuntimeRefresh(false, 160); }
      catch (_) {}
    });
    join.append(session, joinButton); root.append(join);
    const eosAdmin = create("div", "legacy-vertical"); const lobbyName = specialInput("text", "EOS Lobby 名称", "form-medium"); const lobbyMax = specialInput("number", "最大玩家", "form-small"); lobbyMax.value = "16"; const lobbyCount = specialInput("number", "创建数量", "form-small"); lobbyCount.value = "1"; eosAdmin.append(lobbyName, lobbyMax, lobbyCount, specialButton("创建 EOS Lobby", "server.eos.create_lobbies", () => ({ lobby_name: lobbyName.value.trim(), max_players: Number(lobbyMax.value), count: Number(lobbyCount.value) }), details, 3), specialButton("更新全部", "server.eos.update_all", () => ({ lobby_name: lobbyName.value.trim(), max_players: Number(lobbyMax.value) }), details, 3), specialButton("销毁全部", "server.eos.destroy_all", {}, details, 3));
    const managedList = create("select", "fluent-select managed-lobby-list game-control"); managedList.size = 4; const managedActions = create("div", "form-row");
    const updateManaged = specialButton("更新选中 Lobby", "", null, null, 3);
    const destroyManaged = specialButton("删除选中 Lobby", "", null, null, 3);
    const renderManaged = () => {
      const entries = Array.isArray(state.serverData.eos?.managed_lobbies) ? state.serverData.eos.managed_lobbies : [];
      const signature = JSON.stringify(entries.map((entry) => [entry.lobby_id, entry.lobby_name, entry.current_players, entry.max_players]));
      if (managedList.dataset.rowsSignature === signature) return;
      const previousLobbyId = managedList.selectedOptions[0]?.dataset.lobbyId || "";
      const previousScrollTop = managedList.scrollTop;
      managedList.replaceChildren();
      entries.forEach((entry, index) => {
        const label = `${entry.lobby_name || entry.lobby_id || "EOS Lobby"}    ${Number(entry.current_players || 0)}/${Number(entry.max_players || 0) || "?"}`;
        const option = create("option", "", label); option.value = String(index); option.dataset.lobbyId = String(entry.lobby_id || ""); managedList.append(option);
      });
      if (!entries.length) { const empty = create("option", "", "当前没有由 SEMOD 管理的 EOS Lobby"); empty.disabled = true; empty.value = ""; managedList.append(empty); }
      const preserved = [...managedList.options].findIndex((option) => option.dataset.lobbyId === previousLobbyId);
      if (preserved >= 0) managedList.selectedIndex = preserved;
      managedList.dataset.rowsSignature = signature;
      managedList.scrollTop = previousScrollTop;
      window.requestAnimationFrame(() => {
        if (managedList.dataset.rowsSignature === signature) managedList.scrollTop = previousScrollTop;
      });
      updateManaged.disabled = destroyManaged.disabled = !entries.length;
    };
    updateManaged.addEventListener("click", async () => {
      const entry = state.serverData.eos?.managed_lobbies?.[Number(managedList.value)]; if (!entry) return;
      try { await callNative("server.eos.update_lobby", { lobby_id: entry.lobby_id, lobby_name: lobbyName.value.trim() || entry.lobby_name, max_players: Number(lobbyMax.value) }); schedulePageRuntimeRefresh(false, 120); } catch (_) {}
    });
    destroyManaged.addEventListener("click", async () => {
      const entry = state.serverData.eos?.managed_lobbies?.[Number(managedList.value)]; if (!entry) return;
      try { await callNative("server.eos.destroy_lobby", { lobby_id: entry.lobby_id }); schedulePageRuntimeRefresh(false, 120); } catch (_) {}
    });
    managedActions.append(updateManaged, destroyManaged); eosAdmin.append(create("strong", "", "已管理的 EOS Lobby"), managedList, managedActions);
    eosAdmin.hidden = backend !== "eos";
    root.append(eosAdmin);
    root.renderServerState = () => {
      const data = state.serverData[backend] || {};
      const servers = Array.isArray(data.servers) ? data.servers : [];
      if (data.error) status.textContent = `服务器操作失败：${errorText(data.error)}`;
      else if (data.searching) status.textContent = `${backend.toUpperCase()} 正在搜索服务器…`;
      else if (data.joining) status.textContent = `${backend.toUpperCase()} 正在加入服务器…`;
      else status.textContent = `找到 ${servers.length} 个${backend.toUpperCase()}服务器`;
      renderRows();
      if (backend === "eos") renderManaged();
    };
    renderManaged();
    renderRows();
    root.dataset.serverStatus = "1";
    root.dataset.serverBackend = backend;
    return createExpandableSpecial("SEMOD_ServerBrowser", "服务器", root);
  }

  function createDebugSection() {
    const root = create("div", "legacy-vertical debug-root");
    root.append(create("p", "help-text", "点击扫描或刷新后选择类、函数、实例和变量。调试功能仅限 SEDET。"));
    const status = create("div", "status-line", "尚未扫描类");
    const output = create("div", "output-panel", "操作结果会显示在这里");
    const scanRow = create("div", "form-row");
    const scan = specialButton("扫描/刷新类", "", null, null, 100);
    const refreshRules = specialButton("刷新 Hook 规则", "", null, null, 100);
    const startRecord = specialButton("开始记录", "", null, null, 100);
    const stopRecord = specialButton("停止记录", "", null, null, 100);
    const refreshRecords = specialButton("刷新记录", "", null, null, 100);
    const clearRecords = specialButton("清空记录", "", null, null, 100);
    scanRow.append(scan, refreshRules, startRecord, stopRecord, refreshRecords, clearRecords);
    root.append(scanRow, status);
    const classSearch = specialInput("search", "搜索类名 / 完整路径", "form-grow"); const functionSearch = specialInput("search", "搜索函数名 / 定义类", "form-grow"); const instanceSearch = specialInput("search", "搜索实例名 / 完整路径", "form-grow"); const propertySearch = specialInput("search", "搜索变量名 / 类型 / 定义类", "form-grow"); const classList = create("select", "fluent-select debug-list"); classList.size = 10; const functionList = create("select", "fluent-select debug-list"); functionList.size = 10; const instanceList = create("select", "fluent-select debug-list"); instanceList.size = 8; const propertyList = create("select", "fluent-select debug-list"); propertyList.size = 8; const classCount = create("span", "help-text", "0 个类");
    const functionCount = create("span", "help-text", "请先选择类");
    const instanceCount = create("span", "help-text", "请先扫描实例");
    const propertyCount = create("span", "help-text", "请先选择类");
    const listPanel = (title, search, list, count, action = null) => { const panel = create("div", "debug-list-panel"); const heading = create("div", "debug-list-heading"); heading.append(create("strong", "", title)); if (action) heading.append(action); panel.append(heading, search, list, count); return panel; };
    const browser = create("div", "debug-browser");
    const instanceRefresh = specialButton("扫描/刷新实例", "", null, null, 100);
    instanceRefresh.title = "扫描当前类及派生类的已加载实例；批量操作跳过类默认对象";
    browser.append(listPanel("蓝图类 / C++ 类", classSearch, classList, classCount), listPanel("函数（含继承）", functionSearch, functionList, functionCount), listPanel("当前加载实例", instanceSearch, instanceList, instanceCount, instanceRefresh), listPanel("类变量（含继承）", propertySearch, propertyList, propertyCount));
    root.append(browser);

    let classes = [], functions = [], instances = [], properties = [], selectedClass = null, selectedFunction = null, selectedInstance = null, selectedProperty = null, parameters = [], functionCallable = false, instanceScanActive = false;
    const optionData = (select) => select.selectedOptions[0]?.dataset.payload ? JSON.parse(select.selectedOptions[0].dataset.payload) : null;
    const fill = (select, rows, label, search) => { const query = String(search.value || "").trim().toLocaleLowerCase(); select.replaceChildren(); let shown = 0; rows.forEach((row) => { const text = label(row); if (query && !text.toLocaleLowerCase().includes(query)) return; const o = create("option", "", text); o.dataset.payload = JSON.stringify(row); select.append(o); shown += 1; }); return shown; };
    const classLabel = (row) => `[${row.source === "blueprint" ? "蓝图" : "C++"}] ${row.name || "?"}`;
    const functionLabel = (row) => `${row.name || "?"}  ·  定义于 ${row.owner_class || "?"}${row.inherited ? "  ·  继承" : ""}`;
    const instanceLabel = (row) => `${row.is_default_object ? "[CDO] " : ""}#${Number(row.object_index ?? -1)} · ${row.name || "?"} · ${row.class_name || "?"}`;
    const propertyLabel = (row) => `${row.name || "?"}${Number(row.array_dim || 1) > 1 ? `[${Number(row.array_dim)}]` : ""} · ${row.display_type || row.type || "?"} · ${row.inherited ? "继承 · " : ""}${row.writable ? "可读写" : row.readable ? "只读" : "仅列出"}`;
    const renderClasses = () => { const n = fill(classList, classes, classLabel, classSearch); classCount.textContent = `${n} / ${classes.length} 个类`; };
    const renderFunctions = () => { const n = fill(functionList, functions, functionLabel, functionSearch); functionCount.textContent = `${n} 个函数`; };
    const renderInstances = () => { const n = fill(instanceList, instances, instanceLabel, instanceSearch); instanceCount.textContent = `${n} / ${instances.length} 个实例`; };
    const renderProperties = () => { const n = fill(propertyList, properties, propertyLabel, propertySearch); propertyCount.textContent = `${n} 个变量`; };
    [classSearch, functionSearch, instanceSearch, propertySearch].forEach((input) => input.addEventListener("input", () => { if (input === classSearch) renderClasses(); else if (input === functionSearch) renderFunctions(); else if (input === instanceSearch) renderInstances(); else renderProperties(); }));

    const paramsHost = create("div", "legacy-vertical debug-params");
    const target = specialInput("text", "目标实例完整路径（可手动填写）", "form-grow"); const invoke = specialButton("直接调用函数", "", null, null, 3);
    const invokeAll = specialButton("调用全部非 CDO 实例", "", null, null, 3);
    const addRule = specialButton("加入 Hook 踢死列表", "", null, null, 3);
    const functionActions = create("div", "form-row"); functionActions.append(target, invoke, invokeAll, addRule);
    const functionStatus = create("div", "status-line", "选择一个函数读取参数");
    root.append(create("strong", "", "函数参数 / 直接调用"), functionStatus, paramsHost, functionActions);

    const propertyValue = specialInput("text", "选择实例和变量后读取或输入要设置的值", "form-grow"); const arrayIndex = specialInput("number", "数组索引", "form-small"); arrayIndex.value = "0";
    const readProperty = specialButton("读取值", "", null, null, 100);
    const writeProperty = specialButton("设置值", "", null, null, 100);
    const readAllProperty = specialButton("读取全部实例", "", null, null, 100);
    const writeAllProperty = specialButton("设置全部实例", "", null, null, 100);
    const propertyActions = create("div", "form-row"); propertyActions.append(arrayIndex, propertyValue, readProperty, writeProperty, readAllProperty, writeAllProperty);
    const propertyStatus = create("div", "status-line", "选择类变量后可读取属性");
    const propertyBulk = create("div", "output-panel", "");
    root.append(create("strong", "", "变量读取 / 设置"), propertyStatus, propertyActions, propertyBulk);

    const rulesList = create("div", "debug-rule-list");
    const clearRules = specialButton("清空 Hook 规则", "", null, null, 100);
    root.append(create("strong", "", "Hook 踢死列表"), rulesList, clearRules, create("strong", "", "实时 Hook 函数记录"), output);
    const recordSearch = specialInput("search", "筛选函数名", "form-grow"); const recordActorSearch = specialInput("search", "筛选 Actor 类名", "form-grow"); const recordActorOnly = create("input", "game-control"); recordActorOnly.type = "checkbox"; const actorOnlyLabel = create("label", "check-control"); actorOnlyLabel.append(recordActorOnly, create("span", "", "仅 Actor 派生实例"));
    const recordFilters = create("div", "form-row"); recordFilters.append(recordSearch, recordActorSearch, actorOnlyLabel);
    const recordStatus = create("div", "status-line", "记录已停止 · 0 个函数");
    const recordList = create("div", "debug-record-list");
    root.append(recordFilters, recordStatus, recordList);
    let rules = [], records = [], recording = false, recordTimer = 0;
    const ruleListFromConfig = () => {
      const raw = state.config["debug.hook_block_rules"] ?? state.config.debug_hook_block_rules ?? [];
      return Array.isArray(raw) ? raw.filter((row) => row && row.class_full_name && row.function_full_name).map((row) => ({ class_full_name: String(row.class_full_name), function_full_name: String(row.function_full_name) })) : [];
    };
    const saveRules = (next) => { const deduped = []; const seen = new Set(); (next || []).forEach((row) => { const key = `${row.class_full_name}\n${row.function_full_name}`; if (row.class_full_name && row.function_full_name && !seen.has(key)) { seen.add(key); deduped.push({ class_full_name: String(row.class_full_name), function_full_name: String(row.function_full_name) }); } }); state.config["debug.hook_block_rules"] = deduped; saveConfig(); };
    const rememberRule = (row) => { const current = ruleListFromConfig(); if (!current.some((item) => item.class_full_name === row.class_full_name && item.function_full_name === row.function_full_name)) saveRules([...current, row]); };
    const forgetRule = (row) => saveRules(ruleListFromConfig().filter((item) => item.class_full_name !== row.class_full_name || item.function_full_name !== row.function_full_name));
    const restoreSavedRules = async () => {
      if (!state.connected) return;
      const active = new Set((rules || []).map((row) => `${row.class_full_name || ""}\n${row.function_full_name || ""}`));
      for (const row of ruleListFromConfig()) {
        const key = `${row.class_full_name}\n${row.function_full_name}`;
        if (active.has(key)) continue;
        try {
          const data = await callNative("debug.add_block_rule", { class_index: -1, class_full_name: row.class_full_name, function_index: -1, function_full_name: row.function_full_name }, true);
          rules = data.rules || rules;
          active.add(key);
        } catch (_) {}
      }
      renderRules();
    };
    const renderRules = () => { rulesList.replaceChildren(); if (!rules.length) { rulesList.append(create("div", "empty-state", "没有 Hook 规则")); return; } rules.forEach((rule) => { const row = create("div", "debug-rule"); row.append(create("span", "form-grow", `${rule.class_name || rule.class_full_name} · ${rule.function_name || rule.function_full_name} · 命中 ${rule.blocked_count || 0}`)); const remove = button("移除", "fluent-button"); remove.title = "移除这条精确类路径 + 函数路径 Hook 规则"; remove.addEventListener("click", async () => { try { const data = await callNative("debug.remove_block_rule", { rule_id: Number(rule.id) }); rules = data.rules || []; forgetRule(rule); renderRules(); } catch (_) {} }); row.append(remove); rulesList.append(row); }); };
    const renderRecords = () => {
      const functionQuery = String(recordSearch.value || "").trim().toLocaleLowerCase();
      const actorQuery = String(recordActorSearch.value || "").trim().toLocaleLowerCase();
      const actorOnly = Boolean(recordActorOnly.checked);
      const matched = records.filter((row) => {
        const functionName = String(row.function_name || row.function_full_name || "");
        const contextClass = String(row.context_class || "");
        if ((actorOnly || actorQuery) && !Boolean(row.context_is_actor)) return false;
        if (actorQuery && !contextClass.toLocaleLowerCase().includes(actorQuery)) return false;
        return !functionQuery || functionName.toLocaleLowerCase().includes(functionQuery);
      });
      recordList.replaceChildren();
      matched.slice(0, 600).forEach((row) => {
        const functionName = String(row.function_name || row.function_full_name || "?");
        const contextClass = String(row.context_class || "?");
        const owner = String(row.owner_name || "?");
        const flags = Array.isArray(row.flags) && row.flags.length ? row.flags.join(" | ") : "无标记";
        const item = create("div", "debug-record", `#${Number(row.sequence || 0)}  ${contextClass}  ::  ${functionName}  · 定义于 ${owner}  · [${flags}]`);
        item.title = `${row.function_full_name || functionName}\n首次观察实例类: ${contextClass}\nFlags: ${flags}`;
        recordList.append(item);
      });
      const filtering = Boolean(functionQuery || actorQuery || actorOnly);
      recordStatus.textContent = `${recording ? "正在记录" : "记录已停止"} · ${filtering ? `筛选显示 ${Math.min(600, matched.length)} / 匹配 ${matched.length} · ` : ""}显示最新 ${Math.min(600, matched.length)} / 已载入 ${records.length}`;
    };
    const updateRecordControls = (authorized = state.connected) => {
      startRecord.disabled = !authorized || recording;
      stopRecord.disabled = !authorized || !recording;
      refreshRecords.disabled = !authorized;
      clearRecords.disabled = !authorized;
    };
    const updateDebugControls = () => {
      const authorized = state.connected;
      root.querySelectorAll(".game-control").forEach((node) => { node.disabled = !authorized; });
      scan.disabled = !authorized;
      refreshRules.disabled = !authorized;
      instanceRefresh.disabled = !authorized || !selectedClass || instanceScanActive;
      addRule.disabled = !authorized || !selectedClass || !selectedFunction;
      invoke.disabled = !authorized || !selectedFunction || !functionCallable;
      invokeAll.disabled = !authorized || !selectedFunction || !functionCallable;
      propertyValue.disabled = !authorized || !selectedProperty || !selectedProperty.readable;
      arrayIndex.disabled = !authorized || !selectedProperty || Number(selectedProperty.array_dim || 1) <= 1;
      readProperty.disabled = !authorized || !selectedClass || !selectedInstance || !selectedProperty || !selectedProperty.readable;
      writeProperty.disabled = !authorized || !selectedClass || !selectedInstance || !selectedProperty || !selectedProperty.writable;
      readAllProperty.disabled = !authorized || !selectedClass || !selectedProperty || !selectedProperty.readable;
      writeAllProperty.disabled = !authorized || !selectedClass || !selectedProperty || !selectedProperty.writable;
      updateRecordControls(authorized);
    };
    root.syncDebugAvailability = updateDebugControls;
    const debugReady = updateDebugControls;
    const uiYield = () => new Promise((resolve) => window.requestAnimationFrame(() => resolve()));
    const refreshRecordData = async () => {
      if (!state.connected) return;
      try {
        const data = await callNative("debug.get_records", { limit: 600, after_sequence: 0 }, true);
        records = Array.isArray(data?.records)
          ? data.records.slice().sort((a, b) => Number(b.sequence || 0) - Number(a.sequence || 0))
          : [];
        recording = Boolean(data?.recording);
        renderRecords();
        updateRecordControls();
      } catch (_) {}
    };
    const requestClasses = async () => {
      if (!state.connected) return;
      scan.disabled = true; status.textContent = "正在读取本次启动的共享游戏类目录…";
      try {
        const V = globalThis.SECMDService; await V.catalog.load();
        const saved = await V.invoke("reflection_snapshot");
        const force = V.isCompleteReflection(saved) && window.confirm("本次启动已有完整游戏类扫描结果。确定重新扫描吗？取消将直接复用已有结果。");
        const data = await V.catalog.scan(p => { status.textContent = `${p.stage}：${p.current} / ${p.total < 0 ? "待确定" : p.total}`; }, { force });
        classes = [...data.classes];
        classes.sort((a, b) => (a.source === "blueprint" ? 0 : 1) - (b.source === "blueprint" ? 0 : 1) || String(a.name).localeCompare(String(b.name)) || String(a.full_name).localeCompare(String(b.full_name)));
        renderClasses(); status.textContent = `共享完整目录：${classes.length} 类 / ${data.functions.length} 函数`;
        await restoreSavedRules();
      } catch (error) { status.textContent = errorText(error); }
      finally { scan.disabled = false; debugReady(); }
    };
    const requestInstances = async () => { if (!state.connected || !selectedClass) return; instanceScanActive = true; debugReady(); instanceCount.textContent = "正在扫描实例…"; instances = []; selectedInstance = null; let cursor = 0, done = false, limit = -1; try { while (!done) { const data = await callNative("debug.scan_instances", { class_index: Number(selectedClass.object_index), class_full_name: selectedClass.full_name, cursor, limit: 512, budget_us: 350, ...(limit >= 0 ? { scan_limit: limit } : {}) }, true); instances.push(...(data.instances || [])); cursor = Number(data.cursor || cursor); limit = Number(data.scan_limit ?? limit); done = Boolean(data.done); instanceCount.textContent = `正在扫描：${cursor} / ${Math.max(limit, 0)} · 已发现 ${instances.length} 个实例`; done = Boolean(data.done); await uiYield(); } instances.sort((a, b) => Boolean(a.is_default_object) - Boolean(b.is_default_object) || String(a.class_name).localeCompare(String(b.class_name)) || String(a.name).localeCompare(String(b.name))); renderInstances(); instanceCount.textContent = `扫描完成：${instances.length} 个当前加载实例`; } catch (error) { instanceCount.textContent = errorText(error); } finally { instanceScanActive = false; debugReady(); } };
    const classPayload = () => selectedClass ? { class_index: Number(selectedClass.object_index), class_full_name: selectedClass.full_name } : null;
    const functionPayload = () => selectedFunction && classPayload() ? { ...classPayload(), function_index: Number(selectedFunction.object_index), function_full_name: selectedFunction.full_name } : null;
    const instancePayload = () => { const row = selectedInstance || optionData(instanceList); return row ? { object_index: Number(row.object_index), object_full_name: row.full_name } : (target.value.trim() ? { object_path: target.value.trim() } : {}); };
    const propertyBasePayload = () => selectedProperty && classPayload() ? { ...classPayload(), owner_full_name: selectedProperty.owner_full_name || "", property_name: selectedProperty.name, array_index: Number(arrayIndex.value || 0) } : null;
    const propertyPayload = () => selectedInstance && propertyBasePayload() ? { ...propertyBasePayload(), ...instancePayload() } : null;
    const editorFor = (descriptor) => { const row = create("div", "debug-param-row"); row.append(create("label", "form-label", `${descriptor.name} (${descriptor.display_type || descriptor.type || "?"})`)); let input; const type = String(descriptor.type || ""); if (type === "BoolProperty") { input = create("input"); input.type = "checkbox"; input.className = "debug-param-checkbox"; } else if (type === "StructProperty" || type === "ArrayProperty") { input = create("textarea", "fluent-textarea"); input.rows = 2; input.placeholder = "JSON"; } else { input = create("input", "fluent-input form-grow"); input.type = ["FloatProperty", "DoubleProperty", "IntProperty", "Int8Property", "Int16Property", "Int64Property", "UInt16Property", "UInt32Property", "UInt64Property", "ByteProperty", "EnumProperty"].includes(type) ? "number" : "text"; } input.dataset.param = descriptor.name; input.dataset.paramType = type; row.append(input); return row; };
    const argsFromEditors = () => { const args = {}; paramsHost.querySelectorAll("[data-param]").forEach((input) => { if (input.type === "checkbox") args[input.dataset.param] = input.checked; else if (input.dataset.paramType === "StructProperty" || input.dataset.paramType === "ArrayProperty") args[input.dataset.param] = safeJson(input.value); else if (input.type === "number") args[input.dataset.param] = Number(input.value || 0); else args[input.dataset.param] = input.value; }); return args; };
    const loadClassDetails = async () => { if (!selectedClass) return; functions = []; properties = []; renderFunctions(); renderProperties(); instances = []; renderInstances(); functionStatus.textContent = "正在读取函数和变量…"; try { const [f, p] = await Promise.all([callNative("debug.get_functions", classPayload(), true), callNative("debug.get_properties", classPayload(), true)]); functions = f.functions || []; properties = p.properties || []; renderFunctions(); renderProperties(); functionStatus.textContent = `${functions.length} 个函数，${properties.length} 个变量`; } catch (error) { functionStatus.textContent = errorText(error); } };
    classList.addEventListener("change", async () => { selectedClass = optionData(classList); selectedFunction = null; selectedInstance = null; selectedProperty = null; functionCallable = false; await loadClassDetails(); debugReady(); });
    functionList.addEventListener("change", async () => { selectedFunction = optionData(functionList); functionCallable = false; paramsHost.replaceChildren(); parameters = []; debugReady(); const payload = functionPayload(); if (!payload) return; functionStatus.textContent = "正在读取参数元数据…"; try { const data = await callNative("debug.get_function_parameters", payload, true); parameters = data.parameters || []; functionCallable = Boolean(data.callable); parameters.forEach((descriptor) => paramsHost.append(editorFor(descriptor))); functionStatus.textContent = `${parameters.length} 个输入参数${functionCallable ? "，可调用" : "，含不支持的参数类型"}`; } catch (error) { functionStatus.textContent = errorText(error); } finally { debugReady(); } });
    instanceList.addEventListener("change", () => { selectedInstance = optionData(instanceList); const row = selectedInstance; if (row?.full_name) target.value = row.full_name; propertyValue.value = ""; propertyStatus.textContent = row ? `已选择实例：${row.full_name}` : "选择类变量后可读取属性"; debugReady(); });
    propertyList.addEventListener("change", () => { selectedProperty = optionData(propertyList); const dim = Math.max(1, Number(selectedProperty?.array_dim || 1)); arrayIndex.max = String(dim - 1); arrayIndex.disabled = dim <= 1; propertyValue.value = ""; propertyStatus.textContent = selectedProperty ? `${selectedProperty.name} · ${selectedProperty.display_type || selectedProperty.type}${selectedProperty.writable ? " · 可写" : selectedProperty.readable ? " · 只读" : " · 仅列出"}` : "选择类变量后可读取属性"; debugReady(); });
    instanceRefresh.addEventListener("click", requestInstances); scan.addEventListener("click", requestClasses); refreshRules.addEventListener("click", async () => { try { const data = await callNative("debug.get_blocklist", {}, true); rules = data.rules || []; renderRules(); await restoreSavedRules(); } catch (_) {} });
    startRecord.addEventListener("click", async () => { try { const data = await callNative("debug.start_recording", {}, true); recording = Boolean(data?.recording ?? true); renderRecords(); updateRecordControls(); if (!recordTimer) recordTimer = window.setInterval(refreshRecordData, 700); } catch (_) {} });
    stopRecord.addEventListener("click", async () => { try { const data = await callNative("debug.stop_recording", {}, true); recording = Boolean(data?.recording ?? false); renderRecords(); updateRecordControls(); if (recordTimer) { clearInterval(recordTimer); recordTimer = 0; } } catch (_) {} });
    refreshRecords.addEventListener("click", refreshRecordData);
    clearRecords.addEventListener("click", async () => { try { await callNative("debug.clear_records", {}, true); records = []; recording = false; renderRecords(); } catch (_) {} });
    clearRules.addEventListener("click", async () => { try { const data = await callNative("debug.clear_block_rules", {}, true); rules = data.rules || []; saveRules([]); renderRules(); } catch (_) {} });
    addRule.addEventListener("click", async () => { const payload = functionPayload(); if (!payload) return; try { const data = await callNative("debug.add_block_rule", payload); rules = data.rules || []; rememberRule({ class_full_name: payload.class_full_name, function_full_name: payload.function_full_name }); renderRules(); } catch (_) {} });
    invoke.addEventListener("click", async () => { const payload = functionPayload(); if (!payload) return; try { const data = await callNative("debug.invoke_function", { ...payload, ...instancePayload(), args: argsFromEditors() }); output.textContent = JSON.stringify(data, null, 2); } catch (_) {} });
    invokeAll.addEventListener("click", async () => { const payload = functionPayload(); const targets = instances.filter((row) => !row.is_default_object); if (!payload || !targets.length) return showToast("请先扫描到非 CDO 实例", "warning"); const results = []; for (const row of targets) { try { results.push({ target: row.full_name, result: await callNative("debug.invoke_function", { ...payload, object_index: Number(row.object_index), object_full_name: row.full_name, args: argsFromEditors() }, true) }); } catch (error) { results.push({ target: row.full_name, error: errorText(error) }); } } output.textContent = JSON.stringify(results, null, 2); });
    readProperty.addEventListener("click", async () => { const payload = propertyPayload(); if (!payload) return; try { const data = await callNative("debug.read_property", payload); propertyValue.value = data.value ?? JSON.stringify(data.json_value ?? ""); propertyStatus.textContent = `${payload.property_name} = ${propertyValue.value}`; } catch (_) {} });
    writeProperty.addEventListener("click", async () => { const payload = propertyPayload(); if (!payload || !selectedProperty?.writable) return; try { const data = await callNative("debug.write_property", { ...payload, value: propertyValue.value }); propertyStatus.textContent = `${payload.property_name} 已设置为 ${data.value ?? propertyValue.value}`; } catch (_) {} });
    const bulkProperty = async (write) => { const payload = propertyBasePayload(); const targets = instances.filter((row) => !row.is_default_object); if (!payload || !targets.length) return showToast("请先选择变量并扫描到非 CDO 实例", "warning"); const results = []; for (const row of targets) { try { results.push({ target: row.full_name, result: await callNative(write ? "debug.write_property" : "debug.read_property", { ...payload, object_index: Number(row.object_index), object_full_name: row.full_name, ...(write ? { value: propertyValue.value } : {}) }, true) }); } catch (error) { results.push({ target: row.full_name, error: errorText(error) }); } await uiYield(); } propertyBulk.textContent = JSON.stringify(results, null, 2); };
    readAllProperty.addEventListener("click", () => bulkProperty(false)); writeAllProperty.addEventListener("click", () => bulkProperty(true));
    root.querySelectorAll(".game-control").forEach((node) => { });
    if (state.connected) {
      globalThis.SECMDService.invoke("reflection_snapshot").then(data => {
        if (!globalThis.SECMDService.isCompleteReflection(data)) return;
        classes = [...data.classes]; renderClasses(); status.textContent = `已复用完整目录：${classes.length} 类`;
      }).catch(() => {});
    }
    renderRules(); renderRecords(); debugReady();
    if (state.connected) { refreshRecordData(); callNative("debug.get_blocklist", {}, true).then((data) => { rules = data.rules || []; renderRules(); restoreSavedRules(); }).catch(() => {}); }
    return createExpandableSpecial("SEMOD_Debug", "调试", root);
  }

  let developmentPluginHostReady=false;
  const developmentPluginIds=new Set();
  const developmentPluginBridge=SECMDDevelopmentPlugin.createMain({invoke,
    ready:()=>developmentPluginHostReady&&state.connected,
    load:loadDevelopmentPluginBundle,report:(text,kind)=>showToast(text,kind),
  });
  async function loadDevelopmentPluginBundle(job){
    if(!state.connected)throw Error('请先连接 DLL');
    developmentPluginIds.add(job.plugin_id);
    let runtime,record,timer,replacing=false;
    try{
      const inspected=await invoke('inspect_plugin',{request:{path:job.path,password:''}});
      if(inspected.manifest?.plugin_id!==job.plugin_id)throw Error('开发插件身份不匹配');
      SECMD.parse(inspected.source);
      const old=pluginRecords().find(row=>row.plugin_id===job.plugin_id);
      if(old&&!window.confirm('插件“'+(old.name||job.plugin_id)+'”已经安装。重新加载当前开发版本？旧实例将先停止，参数按原插件ID保留。'))return {cancelled:true};
      replacing=true;
      await state.pluginRuntimes.get(job.plugin_id)?.stop();state.pluginRuntimes.delete(job.plugin_id);
      const bundle=await invoke('install_plugin',{request:{path:job.path,password:''}});
      if(bundle.manifest?.plugin_id!==job.plugin_id)throw Error('安装后的开发插件身份不匹配');
      record=await rememberPlugin(bundle,'development','',{disableGlobal:job.disable_global});record.enabled=true;
      runtime=await startPluginRuntime(bundle,{disableGlobal:job.disable_global});
      await Promise.race([runtime.ready,new Promise((_,reject)=>{timer=setTimeout(()=>reject(Error('开发插件启动超过30秒，已停止；请检查全局代码及OnLoaded')),30000);})]);
      if(runtime.closed||runtime.stopping||state.pluginRuntimes.get(job.plugin_id)!==runtime||!state.connected)throw Error('开发插件启动期间已停止或连接失效');
      await saveConfig({immediate:true});
      showToast('已加载开发插件：'+(bundle.manifest.name||job.plugin_id),'success');
      return {loaded:true,plugin_id:job.plugin_id};
    }catch(error){
      try{await runtime?.stop();}catch(cleanup){showToast(errorText(cleanup),'error');}
      if(runtime&&state.pluginRuntimes.get(job.plugin_id)===runtime)state.pluginRuntimes.delete(job.plugin_id);
      if(replacing){record ||= pluginRecords().find(row=>row.plugin_id===job.plugin_id);if(record){record.enabled=false;record.load_error=errorText(error);try{await saveConfig({immediate:true});}catch(saveError){showToast(errorText(saveError),'error');}}}
      throw error;
    }finally{
      clearTimeout(timer);developmentPluginIds.delete(job.plugin_id);const host=document.querySelector('.plugin-host');
      try{if(host)renderManagedPlugins(host,document.querySelector('.plugin-load-output'));}catch(viewError){showToast(errorText(viewError),'error');}
    }
  }

  function normalizePluginAbsolutePath(value) {
    let path = String(value || "").trim();
    if (path.length >= 2 && ((path[0] === '"' && path.at(-1) === '"') || (path[0] === "'" && path.at(-1) === "'"))) path = path.slice(1, -1).trim();
    if (!path) throw new Error("请填写 .seplug 文件绝对路径");
    if (!/^(?:[A-Za-z]:[\\/]|\\\\[^\\/]+[\\/][^\\/]+[\\/])/.test(path) || /[\x00-\x1f]/.test(path)) throw new Error("请输入完整的 SEPLUG 绝对路径，例如 D:\\Plugins\\插件.seplug");
    if (!/\.seplug$/i.test(path)) throw new Error("插件文件必须使用 .seplug 扩展名");
    return path;
  }

  function createPluginSection() {
    const root = create("div", "legacy-vertical");
    const path = specialInput("text", ".seplug 文件绝对路径（可直接输入或粘贴）", "form-grow");
    path.setAttribute("aria-label", "SEPLUG 文件绝对路径"); path.spellcheck = false; path.autocomplete = "off";
    const output = create("div", "output-panel plugin-load-output", "尚未加载自定义插件");
    const host = create("div", "legacy-vertical plugin-host");
    const disableGlobal = document.createElement("input"); disableGlobal.type = "checkbox";
    const disableLabel = create("label", "check-control"); disableLabel.append(disableGlobal, create("span", "", "本次加载禁用全局代码"));
    const choose = button("选择插件", "fluent-button game-control"); const load = button("加载自定义插件", "fluent-button primary");
    load.classList.add("game-control"); load.disabled = !state.connected;
    const marketAccount = specialInput("text", "插件市场账号", "form-grow");
    marketAccount.autocomplete = "username";
    const marketPassword = specialInput("password", "插件市场密码", "form-grow");
    marketPassword.autocomplete = "current-password";
    const marketLogin = button("登录市场", "fluent-button");
    const marketRefresh = button("刷新市场", "fluent-button");
    const marketLogout = button("退出市场", "fluent-button");
    const marketStatus = create("div", "help-text", "插件市场未登录");
    const marketHost = create("div", "plugin-market-host");
    choose.addEventListener("click", async () => {
      if (!state.connected) return showToast("请先连接 DLL", "warning");
      const selected = await invoke("pick_file", { kind: "plugin" }).catch(() => null);
      if (selected) path.value = selected;
    });
    let loadingPlugin = false;
    load.addEventListener("click", async () => {
      if (loadingPlugin) return;
      if (!state.connected) return showToast("请先连接 DLL", "warning");
      let selected;
      try { selected = normalizePluginAbsolutePath(path.value); }
      catch (error) { return showToast(errorText(error), "warning"); }
      path.value = selected; loadingPlugin = true; load.disabled = true;
      try { await installAndStartPlugin(selected, disableGlobal.checked, host, output); }
      catch (error) { output.textContent = errorText(error); showToast(errorText(error), "error"); }
      finally { loadingPlugin = false; load.disabled = !state.connected; }
    });
    path.addEventListener("keydown", (event) => {
      if (event.key === "Enter" && !event.isComposing) { event.preventDefault(); if (!load.disabled) load.click(); }
    });
    const pluginRow = create("div", "form-row", ""); pluginRow.append(path, choose, disableLabel, load);
    const marketRow = create("div", "form-row", ""); marketRow.append(marketAccount, marketPassword, marketLogin, marketRefresh, marketLogout);
    marketLogin.addEventListener("click", async () => {
      if (!marketAccount.value.trim() || !marketPassword.value) return showToast("请输入网站账号和密码", "warning");
      marketLogin.disabled = true; marketStatus.textContent = "正在登录插件市场…";
      try {
        await invoke("marketplace_login", { request: { account: marketAccount.value.trim(), password: marketPassword.value } });
        marketPassword.value = ""; marketStatus.textContent = "插件市场已登录"; await refreshMarketplace();
      } catch (error) { marketStatus.textContent = errorText(error); showToast(errorText(error), "error"); }
      finally { marketLogin.disabled = false; }
    });
    marketRefresh.addEventListener("click", () => refreshMarketplace());
    marketLogout.addEventListener("click", async () => {
      await invoke("marketplace_logout"); marketStatus.textContent = "插件市场未登录"; marketPassword.value = "";
    });
    root.append(pluginRow, marketRow, marketStatus, marketHost, host, output);
    window.setTimeout(() => restoreManagedPlugins(host, output), 0);
    window.setTimeout(() => refreshMarketplace(), 0);
    return createExpandableSpecial("SEMOD_Plugins", "加载自定义插件", root, { allowHide: false, allowReorder: false, fixedPosition: "footer" });
  }

  function pluginRecords() {
    state.config.secommand_plugins ||= { loaded: [] };
    state.config.secommand_plugins.loaded ||= [];
    return state.config.secommand_plugins.loaded;
  }

  async function rememberPlugin(bundle, source = "local", password = "", { disableGlobal = false } = {}) {
    const manifest = bundle.manifest || {};
    const record = {
      plugin_id: manifest.plugin_id,
      name: manifest.name,
      description: manifest.description || "",
      path: bundle.path,
      encrypted: Boolean(bundle.encrypted),
      unreadable: Boolean(bundle.unreadable),
      run_global_code: manifest.run_global_code !== false,
      disable_global: Boolean(disableGlobal),
      source,
      simulated: false,
    };
    if (bundle.encrypted && password) {
      record.password_protected = await invoke("protect_plugin_password", { request: { plugin_id: record.plugin_id, value: password } });
    }
    const records = pluginRecords();
    const old = records.findIndex((entry) => entry.plugin_id === record.plugin_id);
    if (old >= 0) records.splice(old, 1, record); else records.push(record);
    await saveConfig({ immediate: true });
    return record;
  }

  async function installAndStartPlugin(path, disableGlobal, host, output) {
    output.textContent = "正在验证并安装插件容器…";
    let password = "";
    let inspected = await invoke("install_plugin", { request: { path, password } }).catch((error) => ({ error: errorText(error) }));
    if (inspected?.error && /password|密码|加密/i.test(inspected.error)) {
      const entered = window.prompt("该插件已加密，请输入 ZIP 密码", "");
      if (entered === null) { output.textContent = "已取消加载"; return; }
      password = entered;
      inspected = await invoke("install_plugin", { request: { path, password } }).catch((error) => ({ error: errorText(error) }));
    }
    if (inspected?.error) { output.textContent = inspected.error; showToast(inspected.error, "error"); return; }
    const manifest = inspected.manifest || {};
    await rememberPlugin(inspected, "local", password, { disableGlobal });
    await startPluginRuntime(inspected, { disableGlobal });
    output.textContent = `已安装：${manifest.name || "未命名插件"}`;
    renderManagedPlugins(host, output);
  }

  async function refreshMarketplace(append = false, offset = 0) {
    const marketHost = document.querySelector(".plugin-market-host"); if (!marketHost) return;
    if (!append) marketHost.replaceChildren(create("div", "help-text", "正在读取插件市场…"));
    marketHost.querySelector(".market-more")?.remove();
    try {
      const data = await invoke("marketplace_list", { offset });
      if (!append) marketHost.replaceChildren();
      (data.items || []).forEach((item) => {
        const card = create("article", "section-card plugin-market-card");
        const title = create("strong", "", item.name || item.plugin_id);
        const description = create("div", "help-text", item.description || "暂无简介");
        const meta = create("div", "help-text", `${item.author || "匿名"} · ${item.downloads || 0} 次下载`);
        const actions = create("div", "form-row");
        const download = button("下载", "fluent-button");
        const install = button("下载并加载", "fluent-button primary");
        download.addEventListener("click", async () => {
          const password = item.encrypted ? window.prompt("请输入插件 ZIP 密码", "") : "";
          if (password === null) return;
          download.disabled = true; download.textContent = "下载中…";
          try { const result = await invoke("marketplace_download_only", { request: { plugin_id: item.id, password } }); download.textContent = "已下载"; showToast(`已保存到：${result.path}`, "success"); }
          catch (error) { download.disabled = false; download.textContent = "下载"; showToast(errorText(error), "error"); }
        });
        install.addEventListener("click", async () => {
          if (!state.connected) return showToast("请先连接 DLL", "warning");
          const password = item.encrypted ? window.prompt("请输入插件 ZIP 密码", "") : "";
          if (password === null) return;
          install.disabled = true; install.textContent = "下载并校验中…";
          try {
            const bundle = await invoke("marketplace_download", { request: { plugin_id: item.id, password } });
            await rememberPlugin(bundle, "market", password); await startPluginRuntime(bundle, { disableGlobal: false }); install.textContent = "已加载";
            renderManagedPlugins(document.querySelector(".plugin-host"), document.querySelector(".output-panel"));
          } catch (error) { install.disabled = false; install.textContent = "下载并加载"; showToast(errorText(error), "error"); }
        });
        actions.append(download, install); card.append(title, description, meta, actions); marketHost.append(card);
      });
      if (data.next_offset !== null && data.next_offset !== undefined) {
        const more = button("加载更多", "fluent-button market-more");
        more.addEventListener("click", () => refreshMarketplace(true, data.next_offset)); marketHost.append(more);
      }
      if (!marketHost.children.length) marketHost.append(create("div", "help-text", "暂无已发布插件"));
    } catch (error) { marketHost.replaceChildren(create("div", "help-text", errorText(error))); }
  }

  async function restoreManagedPlugins(host, output) {
    if (!state.connected) { if (host) renderManagedPlugins(host, output); return; }
    if (state.pluginRestoreInFlight) return;
    state.pluginRestoreInFlight = true;
    try {
      for (const record of pluginRecords()) {
        if (record.simulated || record.enabled === false || developmentPluginIds.has(record.plugin_id) || state.pluginRuntimes.has(record.plugin_id)) continue;
        let password = "";
        if (record.encrypted) {
          if (!record.password_protected) continue;
          password = await invoke("unprotect_plugin_password", { request: { plugin_id: record.plugin_id, value: record.password_protected } }).catch(() => null);
          if (password === null) continue;
        }
        const bundle = await invoke("inspect_plugin", { request: { path: record.path, password } }).catch(() => null);
        if (bundle && !developmentPluginIds.has(record.plugin_id) && pluginRecords().includes(record) && record.enabled !== false) await startPluginRuntime(bundle, { disableGlobal: Boolean(record.disable_global) });
      }
      const currentHost = document.querySelector(".plugin-host");
      if (currentHost) renderManagedPlugins(currentHost, output);
    } finally { state.pluginRestoreInFlight = false; }
  }

  async function unlockManagedPlugin(record, host, output) {
    const password = window.prompt("请输入该插件本次启动所需的 ZIP 密码", "");
    if (password === null) return;
    const bundle = await invoke("inspect_plugin", { request: { path: record.path, password } }).catch((error) => ({ error: errorText(error) }));
    if (bundle?.error) return showToast(bundle.error, "error");
    await rememberPlugin(bundle, record.source || "local", password, { disableGlobal: Boolean(record.disable_global) });
    await startPluginRuntime(bundle, { disableGlobal: Boolean(record.disable_global) });
    renderManagedPlugins(host, output);
  }

  function renderManagedPlugins(host, output) {
    if (!host) return;
    host.replaceChildren();
    const records = pluginRecords().filter(record => !record.simulated);
    if (!records.length) { host.append(create("div", "empty-state", "没有已安装插件")); return; }
    records.forEach((record) => {
      const card = create("article", "section-card plugin-instance");
      const header = create("header", "section-header"); header.append(create("span", "section-title", `用户插件：${record.name || record.plugin_id}`));
      const runtime = state.pluginRuntimes.get(record.plugin_id);
      const toggle = button(runtime && !runtime.closed ? "停用" : "启用", "fluent-button", async () => {
        if (runtime && !runtime.closed) { await runtime.stop(); state.pluginRuntimes.delete(record.plugin_id); record.enabled = false; }
        else { record.enabled = true; state.pluginRuntimes.delete(record.plugin_id); }
        saveConfig({ immediate: true });
        if (record.enabled) await restoreManagedPlugins();
        renderManagedPlugins(host, output);
      }); header.append(toggle);
      if (!runtime && record.encrypted) {
        const unlock = button("输入密码并解锁", "fluent-button primary", () => unlockManagedPlugin(record, host, output)); header.append(unlock);
      }
      const remove = button("移除", "fluent-button danger", async () => {
        const active = state.pluginRuntimes.get(record.plugin_id); await active?.stop();
        state.pluginRuntimes.delete(record.plugin_id);
        try { await invoke("remove_plugin", { request: { plugin_id: record.plugin_id } }); }
        catch (error) { showToast(errorText(error), "error"); renderManagedPlugins(host, output); return; }
        state.config.secommand_plugins.loaded = pluginRecords().filter((entry) => entry.plugin_id !== record.plugin_id); saveConfig({ immediate: true }); renderManagedPlugins(host, output);
      }); header.append(remove); card.append(header);
      const body = create("div", "section-body");
      if (runtime) renderPluginUi(runtime.bundle, body, output, runtime);
      else body.append(create("div", "empty-state", record.load_error ? "加载失败："+record.load_error : record.encrypted ? "插件待解锁" : "等待 DLL 连接或插件文件无法读取"));
      card.append(body); host.append(card);
    });
  }

  async function startPluginRuntime(bundle, {disableGlobal=false}={}) {
    const id=bundle.manifest?.plugin_id;
    await state.pluginRuntimes.get(id)?.stop();
    const runtime=new SECMDPlugin.Plugin(bundle,{disableGlobal,log:value=>showToast(String(value),'info')});
    state.pluginRuntimes.set(id,runtime);
    runtime.ready.catch(error=>showToast(errorText(error),'error'));
    return runtime;
  }
  function renderPluginUi(bundle,host,output,runtime){runtime.render(host);}
  async function runPluginSource(source,runtime,callback,args,output){
    try { return await runtime.call(callback,args||{}); }
    catch(error){if(output)output.textContent=errorText(error);else showToast(errorText(error),'error');}
  }

  function safeJson(value) { try { return JSON.parse(value || "{}"); } catch (_) { return {}; } }

  function parseSecommandLine(line) {
    const text = line.trim();
    if (!text || text.startsWith("#") || text.startsWith("//")) return null;
    const run = text.match(/^RunNative\(\s*["']([^"']+)["']\s*(?:,\s*(\{.*\}))?\s*\)\s*;?$/i);
    if (run) return { command: run[1], params: safeJson(run[2] || "{}") };
    const native = text.match(/^((?:native|system|map|actor|music|vehicle|server|debug|openclaw)\.[\w.-]+)(?:\s+(\{.*\}))?$/);
    return native ? { command: native[1], params: safeJson(native[2] || "{}") } : null;
  }

  function createSecommandSection() {
    const root = create("div", "legacy-vertical");
    const intro = create("p", "help-text", "");
    const actions = create("div", "form-row");
    const open = button("打开图形化编辑器", "fluent-button primary", async () => {
      try { await invoke("open_secommand_window"); }
      catch (error) { showToast(errorText(error), "error"); }
    });
    open.dataset.local = "true";
    open.disabled = !state.connected;
    actions.append(open);
    root.append(intro, actions);
    return createExpandableSpecial("SEMOD_SECOMMAND", "SECOMMAND 编辑器", root);
  }



  function showMapOrderDialog() {
    state.mapOrderEditor?.dispose();
    const editor = SEMapCatalog.editor({
      getState: () => ({ config: state.config, rows: state.runtimeOptions.maps || [], authored: state.options.maps || [], original: state.mapOrder, complete: state.mapCatalogComplete, scanning: state.mapCatalogScanning }),
      onScan: () => state.connected ? refreshResourceCatalog(true) : Promise.reject(new Error("请先连接 DLL 再扫描")),
      onSave: async preferences => {
        SEMapCatalog.applyPreferences(state.config, preferences);
        refreshMapSelectors();
        await saveMapPreferences({ immediate: true });
        showToast("地图来源与顺序已保存");
      },
    });
    state.mapOrderEditor = editor;
    showModal("地图列表来源与顺序", editor.host);
    if (state.connected) refreshResourceCatalog().catch(error => showToast(errorText(error), "error"));
  }

  async function showViolationLogs() {
    try {
      const body = create("div", "violation-dialog");
      body.dataset.violationDialog = "1";
      body.append(create("p", "help-text", "查看玩家违规记录。"));
      const bar = create("div", "form-row violation-toolbar");
      const count = create("span", "violation-count", "正在加载…");
      const refresh = button("刷新", "fluent-button");
      const clear = button("清空日志", "fluent-button danger");
      refresh.addEventListener("click", async () => {
        refresh.disabled = true;
        try {
          const data = await callNative("system.get_runtime_options", { opened_binding: "runtime_violation_messages" });
          applyRuntimeOptions(data, "system.get_runtime_options", "runtime_violation_messages");
        } catch (_) {} finally { refresh.disabled = false; }
      });
      clear.addEventListener("click", async () => {
        if (!state.violationMessages.length || !window.confirm("确认清空违规日志？\n清空后无法恢复已经保存的玩家违规记录。")) return;
        clear.disabled = true;
        try {
          await callNative("native.anticheat.clear_violation_logs", {});
          state.violationMessages = [];
          updateViolationDialog();
          window.setTimeout(() => refresh.click(), 80);
        } catch (_) { clear.disabled = false; }
      });
      bar.append(count, refresh, clear);
      body.append(bar, create("div", "violation-list"));
      showModal("玩家违规日志", body);
      updateViolationDialog();
      refresh.click();
    } catch (_) {}
  }

  function updateViolationDialog() {
    const body = document.querySelector("[data-violation-dialog]");
    if (!body) return;
    const count = body.querySelector(".violation-count");
    const list = body.querySelector(".violation-list");
    const clear = body.querySelector(".danger");
    if (count) count.textContent = state.violationMessages.length ? `共 ${state.violationMessages.length} 条记录` : "暂无记录";
    if (clear) clear.disabled = !state.violationMessages.length;
    if (!list) return;
    list.replaceChildren();
    if (!state.violationMessages.length) {
      list.append(create("div", "empty-state", "暂无玩家违规记录"));
      return;
    }
    state.violationMessages.forEach((message) => list.append(create("div", "violation-row", message)));
  }

  function showModal(title, content, controls = null) {
    const root = $("modalRoot"); root.replaceChildren(); root.hidden = false;
    const modal = create("div", "modal"); modal.append(create("h2", "", title));
    if (typeof content === "string") modal.append(create("div", "output-panel", content)); else if (content) modal.append(content);
    if (controls) modal.append(controls);
    const close = button("关闭", "fluent-button", () => { root.hidden = true; root.replaceChildren(); });
    const row = create("div", "form-row"); row.style.marginTop = "12px"; row.append(close); modal.append(row); root.append(modal);
    root.addEventListener("click", (event) => { if (event.target === root) close.click(); }, { once: true });
  }

  function renderHome() {
    const dashboard = create("section", "home-dashboard");
    const heading = create("div", "home-heading");
    const headingCopy = create("div", ""); headingCopy.append(create("span", "eyebrow", "SEDET / CONTROL CENTER"), create("h2", "runtime-heading", "SEMOD免费版 控制中心"), create("p", "help-text", "所有常用功能、运行状态与固定项目都从这里进入。"));
    const actions = create("div", "form-row home-actions");
    const refresh = button("刷新状态", "fluent-button primary", () => refreshAll(true)); refresh.title = "刷新 DLL 状态和玩家列表";
    const inject = button("手动注入", "fluent-button", manualInject); inject.title = "将 SEMOD4.dll 注入游戏";
    const retry = button("重试连接", "fluent-button", () => connectDll()); retry.title = "重新连接 DLL";
    actions.append(refresh, inject, retry); heading.append(headingCopy, actions); dashboard.append(heading);
    const connection = create("div", "home-connection-line");
    const spinner = create("span", "connection-spinner"); spinner.hidden = !(!state.connected && state.transportConnected);
    const label = create("span", `connection-status ${state.connected ? "connected" : state.connectionMessage ? "error" : ""}`, state.connectionMessage || "DLL 未连接");
    connection.append(spinner, label); dashboard.append(connection);
    const grid = create("div", "home-stats");
    [["游戏版本", "runtimeGame", "等待 DLL"], ["当前地图", "runtimeMap", "未进入游戏"], ["Steam ID", "runtimeSteam", "未读取"], ["运行时间", "runtimeTime", "00:00:00"]].forEach(([label, id, value]) => { const stat = create("div", "home-stat"); stat.append(create("span", "stat-label", label)); const v = create("strong", "runtime-value", value); v.id = id; stat.append(v); grid.append(stat); });
    dashboard.append(grid); $("pageRoot").append(dashboard);
    const picker = create("section", "pin-picker"); const pickerHeader = create("div", "section-intro"); const pickerTitle = create("div", ""); pickerTitle.append(create("h2", "", "主页固定")); pickerHeader.append(pickerTitle, create("span", "help-text", "把高频动作固定到主页，点击卡片即可执行。")); picker.append(pickerHeader); const row = create("div", "pin-row");
    const kind = create("select", "fluent-select pin-kind"); [["category", "固定功能类"], ["feature", "固定单个功能"]].forEach(([value, label]) => { const o = create("option", "", label); o.value = value; kind.append(o); });
    const search = create("input", "fluent-input pin-search"); search.type = "search"; search.placeholder = "搜索要固定的功能类或功能";
    const refreshTargets = () => {
      target.replaceChildren();
      const query = search.value.trim().toLocaleLowerCase();
      if (kind.value === "category") Object.entries(state.layout.pages).forEach(([page, sections]) => sections.forEach((section) => { const label = `${PAGE_META[page]?.[0] || page} / ${section.title}`; if (!query || (label+" "+translateText(label)).toLocaleLowerCase().includes(query)) { const o = create("option", "", label); o.value = section.id; target.append(o); } }));
      else state.features.forEach((feature) => { const label = `${feature.section_title} / ${feature.title}`; if (!query || (label+" "+translateText(label)).toLocaleLowerCase().includes(query)) { const o = create("option", "", label); o.value = `${feature.section}:${feature.control}`; target.append(o); } });
    };
    const target = create("select", "fluent-select pin-target");
    kind.addEventListener("change", refreshTargets); search.addEventListener("input", refreshTargets); refreshTargets();
    row.append(kind, search, target, button("固定到主页", "fluent-button primary", () => { if (target.value) addPin(kind.value, target.value); })); picker.append(row); $("pageRoot").append(picker);
    const pins = state.config.pinned_items || [];
    if (!pins.length) $("pageRoot").append(create("div", "empty-state", "尚未固定功能类或功能"));
    pins.forEach((pin) => {
      const [sectionId, controlName = ""] = pin.id.split(":");
      const section = sectionById(sectionId);
      if (!section) return;
      const card = createSectionCard(section, { pinned: true, featureOnly: pin.type === "feature" ? controlName : "" });
      if (pin.type === "feature" && !card.querySelector(".section-body")?.childElementCount) return;
      $("pageRoot").append(create("div", "pinned-label", `${pin.type === "category" ? "功能类" : "功能"} · ${section.title}`));
      if (pin.type === "feature") card.querySelector(".section-title").textContent = state.featureByKey.get(pin.id)?.title || section.title;
      $("pageRoot").append(card);
    });
    updateRuntimeCard();
  }

  function updateRuntimeCard() {
    const status = state.runtimeStatus || {};
    if ($("runtimeGame")) $("runtimeGame").textContent = status.game_version || status.game_ver || "—";
    if ($("runtimeMap")) $("runtimeMap").textContent = status.map_name || status.map || "—";
    if ($("runtimeSteam")) $("runtimeSteam").textContent = status.steam_id || "—";
    if ($("runtimeTime")) $("runtimeTime").textContent = status.run_time || status.runtime || "00:00:00";
  }

  function renderHidden() {
    const root = create("section", "settings-card"); root.append(create("h2", "", "已隐藏的功能类")); const list = create("div", "hidden-list");
    const available = new Set(["SEMOD_Music", "SEMOD_DriveVehicles", "SEMOD_Debug", "SEMOD_SECOMMAND"]);
    Object.values(state.layout?.pages || {}).flat().forEach((section) => available.add(section.id));
    const ids = (state.config.hidden_sections || []).filter((id) => available.has(id));
    if (!ids.length) list.append(create("div", "empty-state", "没有隐藏的功能类"));
    ids.forEach((id) => {
      const section = sectionById(id); const row = create("div", "hidden-item"); row.append(create("span", "", section?.title || ({ SEMOD_Music: "音频", SEMOD_DriveVehicles: "驾驶车辆", SEMOD_Debug: "调试", SEMOD_SECOMMAND: "SECOMMAND 编辑器" }[id] || "功能类")), button("恢复显示", "fluent-button", () => { state.config.hidden_sections = ids.filter((item) => item !== id); saveConfig(); renderPage(); })); list.append(row);
    });
    root.append(list); $("pageRoot").append(root);
  }

  function renderSettings() {
    const row = (labelText, control, help = "") => {
      const host = create("div", "setting-row");
      const copy = create("div", "setting-copy");
      copy.append(create("strong", "", labelText));
      if (help) copy.append(create("span", "help-text", help));
      host.append(copy, control);
      return host;
    };
    const select = (items, value) => {
      const control = create("select", "fluent-select setting-control");
      items.forEach(([itemValue, label]) => {
        const option = create("option", "", label);
        option.value = itemValue;
        option.selected = itemValue === value;
        control.append(option);
      });
      return control;
    };
    const toggle = (checked) => {
      const control = create("input", "setting-toggle");
      control.type = "checkbox";
      control.checked = Boolean(checked);
      return control;
    };

    const appearance = create("section", "settings-card");
    appearance.append(create("h2", "", "外观"));
    const lang = select([["system", "跟随系统"], ["zh-CN", "中文"], ["en-US", "English"]], state.config.language || "system");
    const theme = select([["system", "跟随系统"], ["light", "浅色"], ["dark", "深色"]], state.config.theme || "system");
    appearance.append(row("界面语言", lang), row("浅深色", theme));
    const accentControls = create("div", "setting-inline");
    const accent = create("input", "fluent-input color-text");
    accent.value = state.config.accent_color || "#009faa";
    accent.placeholder = "#009faa";
    const color = create("input", "color-picker");
    color.type = "color";
    color.value = /^#[0-9a-f]{6}$/i.test(accent.value) ? accent.value : "#009faa";
    const applyAccent = button("应用", "fluent-button");
    const systemAccent = button("跟随系统色", "fluent-button");
    [color, accent, applyAccent].forEach((control) => { control.disabled = false; });
    if (false) {
      const hint = "主题色需要 Plus 或更高权限";
      color.title = hint; accent.title = hint; applyAccent.title = hint;
    }
    accentControls.append(color, accent, applyAccent, systemAccent);
    const accentStatus = create("span", "help-text", state.config.accent_mode === "system"
      ? "当前：跟随 Windows 系统主题色"
      : `当前：自定义主题色（${String(state.config.accent_color || "#009faa").toUpperCase()}）`);
    appearance.append(row("主题色", accentControls), accentStatus);
    const ringControls = create("div", "setting-inline");
    const ring = create("input", "fluent-input color-text");
    ring.value = state.config.background_tint || "#009faa";
    ring.placeholder = "#009faa";
    const ringColor = create("input", "color-picker");
    ringColor.type = "color";
    ringColor.value = /^#[0-9a-f]{6}$/i.test(ring.value) ? ring.value : "#009faa";
    const applyRing = button("应用", "fluent-button");
    const systemRing = button("跟随主题色", "fluent-button");
    [ringColor, ring, applyRing].forEach((control) => { control.disabled = false; });
    const ringHint = "背景圈会随浅色/深色模式调整透明度；自定义颜色需要 Plus 或更高权限";
    ring.title = ringColor.title = applyRing.title = ringHint;
    ringControls.append(ringColor, ring, applyRing, systemRing);
    const ringStatus = create("span", "help-text", state.config.background_tint_mode === "custom"
      ? `当前：自定义背景圈色（${String(state.config.background_tint || "#009faa").toUpperCase()}）`
      : "当前：跟随主题色（默认）");
    appearance.append(row("背景圈色调", ringControls, "默认跟随主题色；浅色和深色模式会自动调整显示强度。"), ringStatus);
    lang.addEventListener("change", () => {
      state.config.language = lang.value;
      // Rebuild both navigation and page content so every newly-created
      // control is translated immediately, then persist the choice for the
      // next launch and for independent SECOMMAND windows.
      renderNavigation();
      renderPage();
      applyLanguage();
      saveConfig();
    });
    theme.addEventListener("change", () => { state.config.theme = theme.value; state.config.theme_mode = theme.value; applyTheme(); saveConfig(); });
    const commitAccent = (value) => {

      const normalized = String(value || "").trim();
      if (!/^#[0-9a-f]{6}$/i.test(normalized)) {
        accent.focus(); accent.select(); showToast("主题色必须是 #RRGGBB 格式", "warning"); return;
      }
      state.config.accent_mode = "custom";
      state.config.accent_color = normalized.toLowerCase();
      accent.value = state.config.accent_color;
      color.value = state.config.accent_color;
      applyTheme(); saveConfig(); renderPage();
    };
    color.addEventListener("input", () => { accent.value = color.value; commitAccent(color.value); });
    applyAccent.addEventListener("click", () => commitAccent(accent.value));
    systemAccent.addEventListener("click", () => { state.config.accent_mode = "system"; applyTheme(); saveConfig(); renderPage(); });
    const commitRing = (value) => {

      const normalized = String(value || "").trim();
      if (!/^#[0-9a-f]{6}$/i.test(normalized)) {
        ring.focus(); ring.select(); showToast("背景圈色调必须是 #RRGGBB 格式", "warning"); return;
      }
      state.config.background_tint_mode = "custom";
      state.config.background_tint = normalized.toLowerCase();
      ring.value = state.config.background_tint;
      ringColor.value = state.config.background_tint;
      applyTheme(); saveConfig(); renderPage();
    };
    ringColor.addEventListener("input", () => { ring.value = ringColor.value; commitRing(ringColor.value); });
    applyRing.addEventListener("click", () => commitRing(ring.value));
    systemRing.addEventListener("click", () => { state.config.background_tint_mode = "theme"; applyTheme(); saveConfig(); renderPage(); });
    $("pageRoot").append(appearance);

    const integration = create("section", "settings-card");
    integration.append(create("h2", "", "游戏窗口融合"));
    const top = toggle(state.config.always_on_top !== false);
    const keyboard = toggle(Boolean(state.config.game_window?.keyboard_forwarding));
    integration.append(
      row("模组窗口始终置顶", top),
      row("游戏保留键盘焦点（输入控件除外）", keyboard, "录入快捷键时暂停其他功能快捷键。"),
    );
    const keyboardStatus = create("span", "help-text", "");
    keyboardStatus.dataset.keyboardTargetStatus = "true";
    integration.append(keyboardStatus);
    updateKeyboardTargetStatus();
    const blurWrap = create("div", "setting-slider");
    const blur = create("input", "setting-range");
    blur.type = "range"; blur.min = "0"; blur.max = "100"; blur.step = "1";
    blur.value = "0";
    blur.disabled = true;
    const blurValue = create("strong", "setting-value", "已禁用");
    blurWrap.append(blur, blurValue);
    integration.append(row("高斯模糊值", blurWrap, "当前版本暂时禁用高斯模糊。"));
    top.addEventListener("change", () => {
      state.config.always_on_top = top.checked;
      state.config.window = { ...(state.config.window || {}), always_on_top: top.checked };
      invoke("set_window_top", { enabled: top.checked }).catch(() => {});
      saveConfig();
    });
    keyboard.addEventListener("change", () => {
      state.config.game_window = { ...(state.config.game_window || {}), keyboard_forwarding: keyboard.checked };
      state.keyboardBridgeStarted = keyboard.checked;
      setGameKeyboardMode(false, keyboard.checked, keyboard.checked);
      saveConfig();
    });
    state.config.window = { ...(state.config.window || {}), gaussian_blur: 0 };
    $("pageRoot").append(integration);

    const mapsCard = create("section", "settings-card");
    mapsCard.append(create("h2", "", "地图列表"));
    const mapSource = select([["dynamic", "动态扫描"], ["static", "原静态列表"]], SEMapCatalog.source(state.config));
    mapsCard.append(row("地图来源", mapSource, "两种模式分别保存顺序；动态刷新保留现有顺序，只移除消失的地图并插入新增地图。"), button("调整地图顺序", "fluent-button", showMapOrderDialog));
    mapSource.dataset.mapListSource = "true";
    mapSource.addEventListener("change", () => { state.config.map_list_source = mapSource.value; refreshMapSelectors(); saveMapPreferences(); });
    $("pageRoot").append(mapsCard);

    const connection = create("section", "settings-card");
    connection.append(create("h2", "", "DLL 与游戏进程"));
    const autoInject = toggle(state.config.auto_inject === true);
    connection.append(row("启动时自动连接并尝试注入", autoInject));
    const target = create("input", "fluent-input setting-target");
    target.readOnly = true; target.value = "Backrooms-Win64-Shipping.exe";
    connection.append(row("固定注入目标", target, "只会注入该游戏进程，不读取其它进程名。"));
    const connRow = create("div", "form-row");
    connRow.append(button("手动注入", "fluent-button primary", manualInject), button("重试连接", "fluent-button", () => connectDll()));
    connection.append(connRow);
    autoInject.addEventListener("change", () => { state.config.auto_inject = autoInject.checked; saveConfig(); });
    $("pageRoot").append(connection);

    const runtime = create("section", "settings-card");
    runtime.append(create("h2", "", "DLL 状态同步延迟"));
    const pollWrap = create("div", "setting-slider");
    const poll = create("input", "setting-range");
    poll.type = "range"; poll.min = "5"; poll.max = "100"; poll.step = "1";
    poll.value = String(Math.round(Math.max(.05, Math.min(1, Number(state.config.poll_seconds || 1))) * 100));
    const pollValue = create("strong", "setting-value");
    const updatePollLabel = () => { const seconds = Number(poll.value) / 100; pollValue.textContent = `${seconds.toFixed(2)} 秒 · ${(1 / seconds).toFixed(1)} 次/秒`; };
    updatePollLabel(); pollWrap.append(poll, pollValue);
    runtime.append(row("同步间隔", pollWrap, "数值越低，界面状态刷新越快。"));
    poll.addEventListener("input", () => {
      state.config.poll_seconds = Number(poll.value) / 100;
      state.config.runtime_sync = { ...(state.config.runtime_sync || {}), interval_seconds: state.config.poll_seconds };
      updatePollLabel(); schedulePolling(); saveConfig();
    });
    $("pageRoot").append(runtime);

    const safety = create("section", "settings-card");
    safety.append(create("h2", "", "操作确认"));
    const danger = toggle(state.config.danger_confirmation !== false);
    safety.append(row("高风险功能执行前确认", danger, "删除对象、影响玩家或切换关卡前显示确认对话框。"));
    danger.addEventListener("change", () => { state.config.danger_confirmation = danger.checked; saveConfig(); });
    $("pageRoot").append(safety);

    const reset = create("section", "settings-card");
    reset.append(create("h2", "", "恢复默认配置"), button("恢复默认", "fluent-button danger", () => {
      if (!confirm("固定、用户隐藏、主题、热键、地图顺序和折叠设置都会被重置，确定继续吗？")) return;
      state.config = defaultConfig(); state.controlValues = {}; state.comboState = {};
      state.keyboardBridgeStarted = false; state.keyboardTargetAvailable = false;
      applyTheme(); configureHotkeys(); schedulePolling();
      setGameKeyboardMode(true, false, false);
      invoke("set_window_top", { enabled: true }).catch(() => {});
      saveMapPreferences({ immediate: true }); renderPage();
    }));
    $("pageRoot").append(reset);
  }

  function renderAbout() {
    const card = create("section", "settings-card");
    card.append(create("h2", "", RELEASE_TITLE), create("p", "help-text", "作者：SEDET"));
    $("pageRoot").append(card);
  }

  function renderOpenClaw(){SEOpenClaw.render($('pageRoot'),{showModal,showToast,connected:()=>state.connected,active:()=>state.page==="openclaw"});}

  function renderPage() {
    state.runtimeBindings = new Map();
    $("pageRoot").replaceChildren();
    const [title, , subtitle] = PAGE_META[state.page];
    $("pageTitle").textContent = title;
    $("pageSubtitle").textContent = state.page === "home" ? `作者：SEDET　|　${state.config.hotkey_open || "F4"} 显示/隐藏　|　固定项上方标签可直接拖动排序` : subtitle;
    $("playerBar").hidden = !PLAYER_PAGES.has(state.page);
    if (state.page === "home") renderHome();
    else if (["players", "maps", "actors", "other", "mod_settings"].includes(state.page)) renderFeaturePage(state.page);
    else if (state.page === "openclaw") renderOpenClaw();
    else if (state.page === "hidden") renderHidden();
    else if (state.page === "settings") renderSettings();
    else renderAbout();
    setConnection(state.connected, state.connectionMessage, state.transportConnected);
    if (state.page === "home") {
      const line = document.querySelector(".home-connection-line .connection-status");
      const spinner = document.querySelector(".home-connection-line .connection-spinner");
      if (line) line.textContent = state.connectionMessage;
      if (spinner) spinner.hidden = !(!state.connected && state.transportConnected);
    }
    refreshLocationTooltips();
    applyLanguage();
    window.requestAnimationFrame(() => { $("contentShell")?.scrollTo?.(0, 0); });
  }

  function applyRuntimeState(data) {
    if (!data || typeof data !== "object") return;
    let persistedRuntimeChanged = false;
    const previousLifecycle = state.runtimeStatus.world_lifecycle_revision;
    state.runtimeStatus = { ...state.runtimeStatus, ...data };
    const incomingMap = String(data.map_name || data.current_map || "");
    const lifecycleChanged = previousLifecycle !== undefined && data.world_lifecycle_revision !== undefined && previousLifecycle !== data.world_lifecycle_revision;
    if (lifecycleChanged || incomingMap && state.pluginMapName && incomingMap !== state.pluginMapName) {
      state.pluginRuntimes.forEach((runtime) => runtime.mapChanged().catch(error => runtime.fail(error)));
    }
    if (incomingMap) state.pluginMapName = incomingMap;
    if (typeof data.actor_card_visible === "boolean") setActorCardEnabled(data.actor_card_visible);
    for (const [binding, entries] of state.runtimeBindings.entries()) {
      if (!(binding in data)) continue;
      const incoming = data[binding];
      entries.forEach((entry) => {
        const { element, node, kind, locator, command } = entry;
        if (!element?.isConnected) return;
        if (kind === "label") {
          element.textContent = `${node.runtime_prefix || ""}${String(incoming ?? "")}`;
          return;
        }
        if (kind === "button" && typeof incoming === "string") {
          const match = incoming.match(/[（(](开|关)[）)]/);
          if (match) {
            const value = match[1] === "开";
            if (state.config.toggle_cache[command] !== value) persistedRuntimeChanged = true;
            state.config.toggle_cache[command] = value;
            updateToggleControls(command, node);
          } else if (element.tagName === "BUTTON") {
            element.textContent = incoming;
          }
          return;
        }
        if (kind === "number" || kind === "text") {
          if (document.activeElement === element) return;
          if (shouldIgnoreStaleRuntimeValue(binding, incoming)) return;
          if (Date.now() < Number(state.runtimeHoldUntil.get(binding) || 0)) return;
          if (kind === "number" && !Number.isFinite(Number(incoming))) return;
          const value = kind === "number" ? Number(incoming) : String(incoming ?? "");
          element.value = String(value);
          if (locator) {
            if (!Object.prototype.hasOwnProperty.call(state.controlValues, locator)
              || !runtimeValuesEqual(state.controlValues[locator], value)) persistedRuntimeChanged = true;
            state.controlValues[locator] = value;
          }
          return;
        }
        if (kind === "select") {
          if (document.activeElement === element || shouldIgnoreStaleRuntimeValue(binding, incoming)) return;
          if (Date.now() < Number(state.runtimeHoldUntil.get(binding) || 0)) return;
          const options = optionsFor(entry.optionBinding);
          let target = -1;
          if (typeof incoming === "number" && Number.isInteger(incoming) && incoming >= 0 && incoming < element.options.length) target = incoming;
          if (target < 0) {
            target = [...element.options].findIndex((option) => {
              const raw = option.dataset.value;
              return String(raw ?? option.textContent ?? "") === String(incoming)
                || String(option.textContent ?? "") === String(incoming);
            });
          }
          if (target < 0) return;
          element.selectedIndex = target;
          const option = element.options[target];
          const matched = options.find((item) => String(item.value) === String(incoming)) || options[target];
          const value = matched?.value ?? incoming;
          if (locator) {
            if (!Object.prototype.hasOwnProperty.call(state.controlValues, locator)
              || !runtimeValuesEqual(state.controlValues[locator], value)
              || state.comboState[locator]?.index !== options.findIndex((item) => String(item.value) === String(value))) persistedRuntimeChanged = true;
            state.controlValues[locator] = value;
            state.comboState[locator] = {
              index: options.findIndex((item) => String(item.value) === String(value)),
              value,
              label: matched?.label ?? option?.textContent ?? String(value),
              binding: entry.optionBinding,
            };
          }
          return;
        }
        if ((kind === "checkbox" || kind === "button") && typeof incoming === "boolean") {
          let value = incoming;
          const pending = state.pendingToggles.get(command);
          const now = Date.now();
          if (pending) {
            if (value === pending.expected && now >= pending.confirmAfter) state.pendingToggles.delete(command);
            else if (now < pending.expires) value = pending.expected;
            else state.pendingToggles.delete(command);
          }
          // Runtime-bound toggles (for example anti_room_crash_enabled) are
          // authoritative DLL values even when the feature manifest command
          // is only a UI fallback. Cache and repaint every copy using the
          // same command key so pinned Home cards cannot diverge.
          if (state.config.toggle_cache[command] !== value) persistedRuntimeChanged = true;
          state.config.toggle_cache[command] = value;
          if (node?.runtime_binding) {
            if (state.config.toggle_cache[node.runtime_binding] !== value) persistedRuntimeChanged = true;
            state.config.toggle_cache[node.runtime_binding] = value;
          }
          if (locator) {
            if (state.controlValues[locator] !== value) persistedRuntimeChanged = true;
            state.controlValues[locator] = value;
          }
          updateToggleControls(command, node);
          if (node?.runtime_binding) updateToggleControls(node.runtime_binding, node);
        }
      });
    }
    Object.entries(data.control_values || data.values || {}).forEach(([locator, value]) => {
      const key = locator.includes(".") ? locator : null;
      if (key) updateLocatorControls(key, value);
    });
    const incomingToggles = data.toggle_states || data.toggles;
    if (incomingToggles && typeof incomingToggles === "object") {
      const now = Date.now();
      for (const [command, pending] of state.pendingToggles.entries()) {
        if (now >= pending.expires) state.pendingToggles.delete(command);
      }
      let changed = false;
      Object.entries(incomingToggles).forEach(([command, enabled]) => {
        let value = Boolean(enabled);
        const pending = state.pendingToggles.get(command);
        if (pending) {
          if (value === pending.expected && now >= pending.confirmAfter) {
            state.pendingToggles.delete(command);
          } else if (now < pending.expires) {
            // A getter response may have been queued before the setter. Keep
            // the user's requested value until a fresh getter confirms it.
            value = pending.expected;
          } else {
            state.pendingToggles.delete(command);
          }
        }
        if (state.config.toggle_cache[command] !== value) changed = true;
        state.config.toggle_cache[command] = value;
        updateToggleControls(command);
      });
      if (changed) persistedRuntimeChanged = true;
    }
    applyRuntimeOptions(data);
    updateRuntimeCard();
    refreshLocationTooltips();
    if (persistedRuntimeChanged) saveConfig();
  }

  function schedulePageRuntimeRefresh(force = false, delay = 80) {
    if (!state.connected) return;
    state.pageRefreshForce = state.pageRefreshForce || Boolean(force);
    if (state.pageRefreshTimer) return;
    state.pageRefreshTimer = window.setTimeout(async () => {
      state.pageRefreshTimer = 0;
      const requestedForce = state.pageRefreshForce;
      state.pageRefreshForce = false;
      if (state.polling) {
        // The active poll will schedule one follow-up pass in its finally
        // block. Keep the force bit so an explicit refresh is not lost.
        state.pageRefreshAgain = true;
        state.pageRefreshForce = requestedForce;
        return;
      }
      await refreshPageRuntime(requestedForce);
    }, Math.max(0, delay));
  }

  async function refreshPageRuntime(force = false, warmup = false) {
    if (!state.connected) return;
    if (state.polling) {
      state.pageRefreshAgain = true;
      state.pageRefreshForce = state.pageRefreshForce || Boolean(force);
      return;
    }
    state.polling = true;
    try {
      // The Python client requests the global native snapshot without player
      // parameters. Selected-player data has its own getter below; keeping
      // these lanes separate prevents a stale player payload from making the
      // global item count/toggle snapshot look authoritative.
      // Put the visible page's authoritative Getter first. The Tauri pipe is
      // deliberately serialized, so placing global status/options ahead of
      // Actor previously added several complete round trips to every XYZ edit.
      const calls = [];
      if (!warmup && (state.page === "actors" || state.page === "home")) {
        const actorSnapshot = sectionSnapshot("WBP_SpawnActor");
        const entityIndex = Number(actorSnapshot.entity_index ?? -1);
        calls.push(["actor.get_runtime_state", Number.isInteger(entityIndex) && entityIndex >= 0 ? { entity_index: entityIndex } : {}]);
      }
      if (!warmup && state.page === "actors") calls.push(["vehicle.drive.get_state", {}]);
      if (!warmup && (state.page === "players" || state.page === "home")) calls.push(["native.player.get_selected_state", { ...playerPayload() }, state.playerSelectionRevision]);
      if (!warmup && (state.page === "maps" || state.page === "home")) calls.push(["map.get_runtime_state", {}]);
      // A connection/lifecycle warmup only reads the two small global
      // snapshots.  Page-specific scans and the runtime option catalog are
      // scheduled after the first paint so entering a level never stalls the
      // game while the UI is rebuilding every combo box at once.
      calls.push(["native.get_runtime_state", {}, -1], ["system.get_status", {}, -1]);
      if (!warmup) calls.push(["system.get_runtime_options", {}, -1]);
      if (!warmup && state.page === "players") calls.push(["music.get_state", {}]);
      if (!warmup && state.page === "other") calls.push(["server.get_state", { backend: state.serverBackend || "steam" }]);
      for (const [command, params, selectionRevision = -1] of calls) {
        try {
          const forceable = command === "native.get_runtime_state"
            || command === "native.player.get_selected_state"
            || command === "map.get_runtime_state"
            || command === "actor.get_runtime_state"
            || command === "system.get_runtime_options";
          const requestParams = force && forceable
            ? { ...params, force_refresh: true }
            : params;
          const data = await callNative(command, requestParams, true);
          if (command === "native.player.get_selected_state"
            && (selectionRevision !== state.playerSelectionRevision
              || Number(requestParams.player_index) !== Number(playerPayload().player_index))) continue;
          applyRuntimeState(data); applySpecialState(command, data);
        }
        catch (_) {
          // Python polls these state sources independently. An optional getter
          // failure must not starve later native/map/actor value snapshots.
        }
      }
    } finally {
      state.polling = false;
      if (state.pageRefreshAgain) {
        state.pageRefreshAgain = false;
        const followUpForce = state.pageRefreshForce;
        state.pageRefreshForce = false;
        schedulePageRuntimeRefresh(followUpForce, 80);
      }
    }
  }

  function applySpecialState(command, data) {
    if (!data || typeof data !== "object") return;
    if (command === "actor.get_runtime_state") refreshActorListsForState(data);
    if (command === "music.get_state") {
      state.specialState.musicState = { ...data };
      if (data.prepared_path) state.specialState.musicSourcePath = String(data.prepared_path);
      renderMusicState();
    }
    if (command === "vehicle.drive.get_state") {
      state.specialState.vehicleState ||= { located: false, location: null, rotation: null, vehicles: [] };
      Object.assign(state.specialState.vehicleState, data);
      document.querySelector("[data-vehicle-status]")?.renderVehicleState?.(data);
    }
    if (command === "server.get_state" || command === "server.search" || command === "server.join") {
      const backend = String(data.backend || state.serverBackend || "steam").toLowerCase();
      if (backend === "steam" || backend === "eos") {
        // Search/join acknowledgements may omit the already discovered rows;
        // retain them until the authoritative get_state response arrives.
        state.serverData[backend] = { ...(state.serverData[backend] || {}), ...data };
      }
      const root = document.querySelector("[data-server-status]");
      if (!root || String(root.dataset.serverBackend || "steam") !== backend) return;
      if (typeof root.renderServerState === "function") {
        root.renderServerState();
        return;
      }
      const list = root.querySelector(".server-list");
      const managedList = root.querySelector(".managed-lobby-list");
      const details = root.querySelector(".server-details");
      const status = root.querySelector(".status-line");
      const viewData = state.serverData[backend] || data;
      const servers = Array.isArray(viewData.servers) ? viewData.servers : [];
      if (status) {
        if (viewData.error) status.textContent = `服务器操作失败：${errorText(viewData.error)}`;
        else if (viewData.searching) status.textContent = `${backend.toUpperCase()} 正在搜索服务器…`;
        else if (viewData.joining) status.textContent = `${backend.toUpperCase()} 正在加入服务器…`;
        else status.textContent = `找到 ${servers.length} 个${backend.toUpperCase()}服务器`;
      }
      if (list) {
        list.replaceChildren();
        servers.forEach((entry, index) => {
          const current = Number(entry.current_players ?? entry.member_count ?? 0);
          const maximum = Number(entry.max_players ?? entry.member_limit ?? 0);
          const ping = Number(entry.ping_ms);
          const title = String(entry.lobby_name || entry.name || "未命名服务器");
          const option = create("option", "", `${title}    ${current}/${maximum || "?"} ${translateText("人")}${Number.isFinite(ping) && ping >= 0 ? `    ${ping} ms` : ""}`);
          option.value = String(index);
          option.dataset.runtimeValue = "true";
          list.append(option);
        });
        if (servers.length) list.selectedIndex = 0;
        else {
          const empty = create("option", "", viewData.searching ? "正在搜索服务器…" : "没有搜索到服务器");
          empty.value = ""; empty.disabled = true; list.append(empty);
        }
        list.dispatchEvent(new Event("change"));
      }
      if (details && viewData.error) details.textContent = errorText(viewData.error);
      if (managedList && backend === "eos" && Object.prototype.hasOwnProperty.call(data, "managed_lobbies")) {
        const entries = Array.isArray(data.managed_lobbies) ? data.managed_lobbies : [];
        managedList.replaceChildren();
        entries.forEach((entry, index) => {
          const label = `${entry.lobby_name || entry.lobby_id || "EOS Lobby"}    ${Number(entry.current_players || 0)}/${Number(entry.max_players || 0) || "?"}`;
          const option = create("option", "", label); option.value = String(index); option.dataset.runtimeValue = "true"; managedList.append(option);
        });
        if (!entries.length) { const empty = create("option", "", "当前没有由 SEMOD 管理的 EOS Lobby"); empty.value = ""; empty.disabled = true; managedList.append(empty); }
        const managedActions = root.querySelectorAll(".managed-lobby-list ~ .form-row button");
        managedActions.forEach((buttonNode) => { buttonNode.disabled = !entries.length; });
      }
    }
  }

  function formatTime(seconds) {
    const value = Math.max(0, Math.floor(Number(seconds || 0))); const h = Math.floor(value / 3600), m = Math.floor((value % 3600) / 60), s = value % 60;
    return h ? `${h}:${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}` : `${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}`;
  }

  async function refreshAll(force = false, warmup = false) {
    // Player enumeration and runtime snapshots are independent in Python.
    // Keep every bound control alive through a transient player-list failure.
    await Promise.allSettled([refreshPlayers(), refreshPageRuntime(force, warmup)]);
  }

  function schedulePolling() {
    clearInterval(state.pollTimer);
    const ms = Math.max(50, Math.min(1000, Number(state.config.poll_seconds || .35) * 1000));
    // Match the current Python UI: probing/injection starts only from the
    // visible Retry/Manual Inject actions. A disconnected background timer
    // must never seize the IPC lane or make an offline editor appear frozen.
    state.pollTimer = window.setInterval(() => { if (state.connected) refreshAll(false); }, ms);
  }

  function applyTheme() {
    const theme = state.config.theme === "system" ? (matchMedia("(prefers-color-scheme: light)").matches ? "light" : "dark") : state.config.theme;
    document.documentElement.dataset.theme = theme || "dark";
    const configuredAccent = String(state.config.accent_color || "").trim().toLowerCase();
    const accent = state.config.accent_mode === "custom" && /^#[0-9a-f]{6}$/i.test(configuredAccent)
      ? configuredAccent : "#009faa";
    document.documentElement.style.setProperty("--accent", accent);
    document.documentElement.style.setProperty("--accent-hover", `color-mix(in srgb, ${accent} 76%, white)`);
    document.documentElement.style.setProperty("--accent-soft", `color-mix(in srgb, ${accent} 20%, transparent)`);
    document.documentElement.style.setProperty("--accent-soft-hover", `color-mix(in srgb, ${accent} 30%, transparent)`);
    const ring = state.config.background_tint_mode === "custom"
      && /^#[0-9a-f]{6}$/i.test(String(state.config.background_tint || ""))
      ? String(state.config.background_tint).toLowerCase() : accent;
    document.documentElement.style.setProperty("--ring-color", ring);
    document.documentElement.style.setProperty("--ring-alpha", theme === "light" ? "13%" : "19%");
    state.config.window = { ...(state.config.window || {}), gaussian_blur: 0 };
    document.documentElement.style.setProperty("--window-blur", "0px");
    document.documentElement.style.setProperty("--window-fill", "100%");
  }

  function bindShell() {
    $("navToggle").addEventListener("click", () => $("sidebar").classList.toggle("expanded"));
    $("backButton").addEventListener("click", () => { const previous = state.history.pop(); if (previous) { state.page = previous; renderNavigation(); renderPage(); } });
    $("retryButton").addEventListener("click", () => connectDll());
    $("injectButton").addEventListener("click", manualInject);
    $("refreshPlayersButton").addEventListener("click", refreshPlayers);
    $("playerSearch").addEventListener("input", filterPlayers);
    $("playerSelect").addEventListener("change", () => {
      state.playerSelectionRevision += 1;
      const selectionRevision = state.playerSelectionRevision;
      const payload = { ...playerPayload() };
      state.specialState.musicSelectedIdentities = [];
      refreshMusicTargets();
      if (state.connected) callNative("native.player.get_selected_state", payload, true).then((data) => {
        if (selectionRevision !== state.playerSelectionRevision
          || Number(payload.player_index) !== Number(playerPayload().player_index)) return;
        applyRuntimeState(data);
      }).catch(() => {});
    });
    $("minimizeButton").addEventListener("click", () => window.__TAURI__?.window?.getCurrentWindow?.().minimize());
    $("maximizeButton").addEventListener("click", () => window.__TAURI__?.window?.getCurrentWindow?.().toggleMaximize());
    $("closeButton").addEventListener("click", async () => {
      await captureMainWindowGeometry();
      saveConfig({ immediate: true });
      await flushConfigSave();
      await Promise.allSettled([...state.pluginRuntimes.values()].map(runtime=>runtime.stop()));
      invoke("close_window").catch(() => window.close());
    });
    bindWindowPersistence();
    bindGameKeyboardBridge();
    document.addEventListener("pointermove", moveSectionDrag);
    document.addEventListener("pointerup", endSectionDrag);
    document.addEventListener("pointercancel", endSectionDrag);
  }

  async function initialize() {
    // A missing optional shell node should not prevent the legacy page from
    // rendering.  Keep initialization alive and report the problem in the
    // page rather than leaving a blank, apparently hung window.
    try {
      bindShell();
      installLanguageObserver();
    } catch (error) {
      console.error("SEMOD shell initialization failed", error);
      try { showToast(`界面初始化失败：${errorText(error)}`, "error", 10000); } catch (_) {}
    }
    const startupRoot = $("pageRoot");
    if (startupRoot) startupRoot.replaceChildren(create("div", "empty-state", "正在加载界面资源…"));
    const listen = window.__TAURI__?.event?.listen;
    if (typeof listen === "function") {
      // Event registration is independent of the first paint.  Some Tauri
      // versions resolve listen() only after the native event bridge starts;
      // awaiting it here could postpone every resource fetch and make startup
      // appear dead.  Register all three listeners without serializing them.
      const register = (eventName, handler) => {
        try {
          return Promise.resolve(listen(eventName, handler)).catch(() => null);
        } catch (_) {
          return Promise.resolve(null);
        }
      };
      void Promise.allSettled([
        register("development-plugin-pending", () => { void developmentPluginBridge.wake(); }),
        register("config-updated", () => { void reloadMapPreferences().catch(() => {}); }),
        register("native-hotkey-error", (event) => {
          showToast(errorText(event?.payload || "hotkey_request_failed"), "error", 6500);
        }),
        register("hotkey-event", (event) => {
        const payload = event?.payload || {};
        if (!state.connected) return;
        if (payload.kind === "destroy_actor") callNative("native.hotkey.destroy_crosshair_actor", {}, true).catch(() => {});
        else if (payload.kind === "destroy_all_entities") callNative("native.hotkey.destroy_all_entities", {}, true).catch(() => {});
        else if (payload.kind === "fly") sendFlyHotkey(payload.enabled);
        else if (payload.kind === "custom") triggerCustomHotkey(payload.feature_id);
        }),
        register("keyboard-overlay-show", () => {
        if (state.keyboardBridgeStarted) setGameKeyboardMode(false, true);
        }),
      ]).catch(() => {});
    }
    try {
      const [layout, manifest, options, mapOrder, i18nCatalog] = await Promise.all([
        fetchJsonAsset("data/legacy_widget_layout.json"),
        fetchJsonAsset("data/native_feature_manifest.json"),
        fetchJsonAsset("data/source_options.json"),
        fetchJsonAsset("data/map_order.json"),
        // The Python client has a complete display catalog.  Keep it as a
        // data asset so every legacy label gets the same English wording,
        // while identifiers and runtime values remain untouched.
        fetchJsonAsset("data/i18n_en.json").catch(() => ({})),
      ]);
      if (i18nCatalog && typeof i18nCatalog === "object") {
        globalThis.SEMODI18n?.merge(i18nCatalog);
      }
      state.layout = layout;
      state.features = Array.isArray(manifest) ? manifest : (manifest.features || []);
      state.features.forEach((feature) => state.featureByKey.set(`${feature.section}:${feature.control}`, feature));
      state.options = options || {};
      state.mapOrder = Array.isArray(mapOrder) ? mapOrder : [];
      try {
        const loaded = await invokeStartup("load_user_config", {}, 1500);
        state.config = { ...defaultConfig(), ...(loaded || {}) };
        const loadedPollSeconds = Number(loaded?.poll_seconds ?? loaded?.runtime_sync?.interval_seconds);
        if (Number.isFinite(loadedPollSeconds)) state.config.poll_seconds = Math.max(.05, Math.min(1, loadedPollSeconds));
        state.config.collapsed_sections ||= {};
        state.config.pinned_items ||= defaultConfig().pinned_items;
        state.config.toggle_cache ||= {};
        state.config.custom_hotkeys ||= [];
        state.config.server_browser ||= defaultConfig().server_browser;
        state.config.secommand_plugins ||= defaultConfig().secommand_plugins;
        state.config.secommand_plugins.loaded ||= [];
        state.config.background_tint_mode = state.config.background_tint_mode === "custom" ? "custom" : "theme";
        state.config.background_tint = /^#[0-9a-f]{6}$/i.test(String(state.config.background_tint || ""))
          ? String(state.config.background_tint).toLowerCase() : "#009faa";
      } catch (_) {}
      // Window geometry is cosmetic.  Never make a native window operation
      // part of the critical path for rendering the page.
      void Promise.resolve(restoreMainWindowGeometry()).catch(() => {});
      developmentPluginHostReady=true;void developmentPluginBridge.wake();
      state.controlValues = { ...(state.config.control_values || {}) };
      state.comboState = { ...(state.config.combo_state || {}) };
      if (!state.config.map_order?.length) state.config.map_order = [...state.mapOrder];
      configureHotkeys();
      applyTheme();
      // Keep "跟随系统" live while the window remains open.  Chromium's
      // media-query event is the same source used for the initial theme
      // choice, so the ring alpha and system accent stay in sync as well.
      const colorScheme = window.matchMedia?.("(prefers-color-scheme: light)");
      const onColorSchemeChange = () => {
        if (state.config.theme === "system" || state.config.accent_mode === "system") applyTheme();
      };
      if (colorScheme?.addEventListener) colorScheme.addEventListener("change", onColorSchemeChange);
      else colorScheme?.addListener?.(onColorSchemeChange);
      renderNavigation();
      // Give WebView2 one event-loop turn to paint the shell/navigation before
      // constructing the full legacy widget tree.  The latter is deliberately
      // faithful to the Python layout and can contain many controls; without
      // this yield a cold start looked like a dead/blank window even though JS
      // was still doing synchronous DOM work.
      const pageRoot = $("pageRoot");
      if (pageRoot && !pageRoot.childElementCount) {
        pageRoot.append(create("div", "empty-state", "正在加载界面…"));
      }
      await new Promise((resolve) => window.setTimeout(resolve, 0));
      renderPage();
      const connection = await invokeStartup("connection_state", {}, 1000).catch(() => null);
      if (connection?.connected) {
        setConnection(true, "已连接 DLL", true);
        // Use cache-backed startup reads only after the first frame.  Native
        // IPC is serialized with the game thread and may wait during level
        // transitions; it must never delay initial UI rendering.
        window.setTimeout(() => {
          void refreshAll(false, true).catch(() => {});
          schedulePageRuntimeRefresh(false, 350);
          void restoreManagedPlugins(null, null).catch(() => {});
        }, 0);
      }
      else setConnection(false, "DLL 未连接（可手动重试或注入）", false);
      schedulePolling();
    } catch (error) {
      $("pageRoot")?.replaceChildren(create("div", "empty-state", `界面资源加载失败：${errorText(error)}`));
      showToast(errorText(error), "error", 10000);
    }
  }

  document.addEventListener("DOMContentLoaded", initialize);
})();
