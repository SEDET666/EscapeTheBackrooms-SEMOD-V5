(function(root){
  'use strict';
  root.SEPluginDesigner={open(context){
    const {state,invoke,setStatus,syncSourceFromGraph,syncGraphFromCodeNow}=context;
    const DESIGNER_KEY='semod-free-plugin-designer';
    const $=id=>document.getElementById(id),string=value=>String(value??'');
    const parseJson=(text,fallback)=>{try{return JSON.parse(text);}catch{return fallback;}};
    const create=(tag,className='',text='')=>{const el=document.createElement(tag);el.className=className;el.textContent=text;return el;};
    const closeDialog=()=>{const el=$('dialogRoot');el.__dialogCleanup?.();el.replaceChildren();el.hidden=true;};
  const DESIGNER_TYPES = [
    ["text", "文本框"], ["multiline", "多行文本框"], ["label", "文本"],
    ["multiline_label", "多行文本"], ["button", "按钮"], ["number", "数值框"],
    ["list", "列表框"], ["combo", "下拉选择框"], ["checkbox", "复选框"], ["file", "音频文件选择"],
  ];
  function designerDefault(type) {
    const common = { type, stretch: 0 };
    if (type === "text") return { ...common, preset: "", bind: "", getter: "", readonly: false, callback: "", stretch: 1 };
    if (type === "multiline") return { ...common, preset: "", bind: "", getter: "", readonly: false, callback: "", height: 140, dynamic_height: false, stretch: 1 };
    if (type === "label") return { ...common, preset: "文本", bind: "", getter: "" };
    if (type === "multiline_label") return { ...common, preset: "多行文本", bind: "", getter: "", height: 100, dynamic_height: true, stretch: 1 };
    if (type === "button") return { ...common, text: "按钮", text_bind: "", text_getter: "", callback: "" };
    if (type === "checkbox") return { ...common, text: "开关", preset: false, bind: "", getter: "", callback: "", persist: false };
    if (type === "file") return { ...common, file_kind: "audio", preset: "", bind: "", getter: "", callback: "", persist: false, stretch: 1 };
    if (type === "number") return { ...common, number_type: "float", preset: 0, bind: "", getter: "", readonly: false, callback: "" };
    if (type === "list") return { ...common, items: [], items_bind: "", items_getter: "", selected: 0, selected_bind: "", selected_getter: "", callback: "", height: 120, stretch: 1 };
    return { ...common, items: [], items_bind: "", items_getter: "", selected: 0, selected_bind: "", selected_getter: "", callback: "" };
  }

  function showPluginDesigner() {
    const root = $("dialogRoot");
    root.__dialogCleanup?.();
    root.replaceChildren();
    const dialog = create("section", "dialog plugin-designer");
    const heading = create("header", "dialog-heading"); heading.append(create("strong", "", "SEPLUG 插件 UI 设计器"));
    const meta = create("div", "plugin-meta");
    const savedDraft = state.designer || {};
    const name = document.createElement("input"); name.placeholder = "插件名称"; name.value = savedDraft.name || "我的 SECOMMAND 插件";
    const description = document.createElement("input"); description.placeholder = "插件简介"; description.value = savedDraft.description || "";
    const id = document.createElement("input"); id.placeholder = "plugin_id"; id.value = savedDraft.plugin_id || "my_plugin";
    const runGlobal = document.createElement("input"); runGlobal.type = "checkbox"; runGlobal.checked = savedDraft.run_global_code !== false; runGlobal.title = "默认执行全局代码";
    const runGlobalLabel = create("label", "developer-toggle"); runGlobalLabel.append(runGlobal, create("span", "", "执行全局代码"));
    const rate=document.createElement('input');rate.type='number';rate.min='0';rate.max='100000';rate.step='1';rate.value=String(savedDraft.calls_per_second??60);rate.title='游戏函数每秒执行上限；0 表示不限次数';
    const rateLabel=create('label','developer-toggle');rateLabel.append(create('span','','UE调用/秒'),rate);
    const encrypt = document.createElement("input"); encrypt.type = "checkbox"; encrypt.title = "ZIP 密码加密";
    const encryptLabel = create("label", "developer-toggle"); encryptLabel.append(encrypt, create("span", "", "密码加密"));
    const password = document.createElement("input"); password.type = "password"; password.placeholder = "加密密码"; password.disabled = true;
    encrypt.addEventListener("change", () => { password.disabled = !encrypt.checked; });
    const unreadable=document.createElement('input'); unreadable.type='checkbox';
    const unreadableLabel=create('label','developer-toggle'); unreadableLabel.append(unreadable,create('span','','不可读'));
    meta.append(name,description,id,runGlobalLabel,rateLabel,encryptLabel,password,unreadableLabel);
    const body = create("div", "designer-body");
    const palettePane = create("section", "designer-pane"); palettePane.append(create("h3", "", "控件库（拖拽或点击添加）"));
    const palette = create("div", "designer-palette"); palettePane.append(palette);
    const centerPane = create("section", "designer-pane"); centerPane.append(create("h3", "", "插件 UI 布局（行和控件均可拖动）"));
    const rowsHost = create("div", "designer-rows"); centerPane.append(rowsHost);
    const propPane = create("section", "designer-pane"); propPane.append(create("h3", "", "选中控件属性"));
    const props = create("div", "designer-properties"); propPane.append(props);
    body.append(palettePane, centerPane, propPane);
    const footer = create("footer", "dialog-actions");
    const addRow = create("button", "tool-button", "添加水平行"); const preview = create("button", "tool-button", "预览");
    const cancel = create("button", "tool-button", "关闭"); const build = create("button", "tool-button primary", "打包 .seplug");
    const loadDevelopment=create('button','tool-button primary','加载开发中插件');
    loadDevelopment.title='临时打包当前代码和布局，实际加载到主界面的已加载插件列表';
    const disableGlobal=document.createElement('input');disableGlobal.type='checkbox';disableGlobal.checked=!!state.developmentDisableGlobal;
    const disableLabel=create('label','developer-toggle');disableLabel.append(disableGlobal,create('span','','本次加载禁用全局代码'));
    disableGlobal.addEventListener('change',()=>{state.developmentDisableGlobal=disableGlobal.checked;context.persist?.();});
    footer.append(addRow, preview, disableLabel, loadDevelopment, cancel, build);
    loadDevelopment.addEventListener('click',async()=>{
      if(loadDevelopment.disabled)return;loadDevelopment.disabled=true;
      try{persistDraft();await context.loadDevelopmentPlugin();}
      catch(e){const text=String(e.message||e);setStatus(text);props.append(create('p','dialog-error',text));}
      finally{loadDevelopment.disabled=false;}
    });
    const workspace=create('div','designer-workspace');workspace.append(body);const aiButton=create('button','tool-button','AI 开发');heading.append(aiButton);dialog.append(heading, meta, workspace, footer); root.append(dialog); root.hidden = false;
    const draft = { rows: Array.isArray(savedDraft.ui?.rows) ? savedDraft.ui.rows.map((row) => ({ controls: Array.isArray(row.controls) ? row.controls.map((control) => ({ ...control })) : [] })) : [] };
    let selected = null;
    let drag = null;
    let suppressedClickTarget = null;
    let aiMount=null,detachAI=null;
    const designerAbort = new AbortController();
    root.__dialogCleanup = () => {
      detachAI?.();aiMount?.close();designerAbort.abort();
      document.body.classList.remove("designer-dragging");
      document.querySelectorAll(".designer-drag-ghost").forEach((node) => node.remove());
    };
    const rowsConfig = () => ({ rows: draft.rows.map((row) => ({ controls: row.controls.map((control) => {
      const result = { ...control };
      if (["list", "combo"].includes(result.type)) {
        if (typeof result.itemsText === "string") result.items = result.itemsText.split(/\r?\n/);
        delete result.itemsText;
      }
      return result;
    }) })) });
    const persistDraft = () => { const value={name:name.value,description:description.value,plugin_id:id.value,run_global_code:runGlobal.checked,calls_per_second:Number(rate.value),ui:rowsConfig()};if(globalThis.SECMDDesignerAI.manual(state,value)){context.persist?.();context.refreshDesigner?.();}try{localStorage.setItem(DESIGNER_KEY,JSON.stringify(state.designer));}catch(e){setStatus('设计草稿保存失败：'+String(e.message||e));} };
    [name, description, id, runGlobal, rate].forEach((control) => control.addEventListener("change", persistDraft));
    const graphBindings = () => {
      const ast=SECMD.parse(state.source);
      const globals=ast.body.filter(n=>n.kind==='let');
      const functions=ast.body.filter(n=>n.kind==='fn');
      return {
        globals:type=>globals.filter(n=>n.type===type||n.type==='any').map(n=>n.name),
        functions:(types,result='')=>functions.filter(n=>n.params.length===types.length&&n.params.every((p,i)=>p.type==='any'||p.type===types[i])&&(!result||n.type==='any'||n.type===result)).map(n=>n.name)
      };
    };
    const clearDropMarkers = () => {
      rowsHost.classList.remove("drag-over");
      rowsHost.querySelectorAll(".drag-over, .drag-target").forEach((node) => node.classList.remove("drag-over", "drag-target"));
    };
    const startPointerDrag = (event, payload, label) => {
      if (event.button !== 0 || event.target.closest(".icon-button")) return;
      event.currentTarget?.setPointerCapture?.(event.pointerId);
      drag = { ...payload, source: event.currentTarget, pointerId: event.pointerId, startX: event.clientX, startY: event.clientY, x: event.clientX, y: event.clientY, label, active: false, ghost: null, targetRow: null, targetIndex: null };
    };
    const locateDesignerTarget = (clientX, clientY) => {
      clearDropMarkers();
      const hit = document.elementFromPoint(clientX, clientY);
      if (!hit || !rowsHost.contains(hit)) return;
      const control = hit.closest(".designer-control");
      const row = hit.closest(".designer-row");
      if (row) {
        drag.targetRow = Number(row.dataset.row);
        drag.targetIndex = control
          ? Number(control.dataset.index) + (clientX > control.getBoundingClientRect().left + control.getBoundingClientRect().width / 2 ? 1 : 0)
          : draft.rows[drag.targetRow].controls.length;
        row.classList.add("drag-over");
        if (control) control.classList.add("drag-target");
      } else {
        drag.targetRow = draft.rows.length ? draft.rows.length - 1 : 0;
        drag.targetIndex = draft.rows.length ? draft.rows[drag.targetRow].controls.length : 0;
        rowsHost.classList.add("drag-over");
      }
    };
    const applyPointerDrop = () => {
      if (!drag || drag.targetRow == null) return;
      if (drag.kind === "row") {
        if (!draft.rows.length) return;
        const from = Math.max(0, Math.min(draft.rows.length - 1, drag.rowIndex));
        let to = Math.max(0, Math.min(draft.rows.length - 1, drag.targetRow));
        const moved = draft.rows.splice(from, 1)[0];
        // targetRow denotes the row under the pointer, not an insertion slot.
        // After removing a row, inserting at that same index places it after
        // the row that was under the pointer (the expected drag behaviour).
        draft.rows.splice(to, 0, moved);
        selected = null;
        return;
      }
      if (!draft.rows.length) draft.rows.push({ controls: [] });
      let targetRow = Math.max(0, Math.min(draft.rows.length - 1, drag.targetRow));
      let targetIndex = Math.max(0, Math.min(draft.rows[targetRow].controls.length, Number(drag.targetIndex) || 0));
      if (drag.kind === "palette") {
        draft.rows[targetRow].controls.splice(targetIndex, 0, designerDefault(drag.type));
        return;
      }
      if (drag.kind === "control") {
        const sourceRow = draft.rows[drag.rowIndex];
        if (!sourceRow || !sourceRow.controls[drag.index]) return;
        const moved = sourceRow.controls.splice(drag.index, 1)[0];
        if (drag.rowIndex === targetRow && drag.index < targetIndex) targetIndex -= 1;
        targetIndex = Math.max(0, Math.min(draft.rows[targetRow].controls.length, targetIndex));
        draft.rows[targetRow].controls.splice(targetIndex, 0, moved);
        selected = null;
      }
    };
    document.addEventListener("pointermove", (event) => {
      if (!drag || event.pointerId !== drag.pointerId) return;
      drag.x = event.clientX; drag.y = event.clientY;
      if (!drag.active && Math.hypot(event.clientX - drag.startX, event.clientY - drag.startY) < 5) return;
      if (!drag.active) {
        drag.active = true;
        drag.ghost = create("div", "designer-drag-ghost", drag.label);
        document.body.append(drag.ghost);
        document.body.classList.add("designer-dragging");
      }
      event.preventDefault();
      drag.ghost.style.left = `${event.clientX + 14}px`;
      drag.ghost.style.top = `${event.clientY + 14}px`;
      locateDesignerTarget(event.clientX, event.clientY);
    }, { signal: designerAbort.signal });
    const endPointerDrag = (event) => {
      if (!drag || event.pointerId !== drag.pointerId) return;
      const wasActive = drag.active;
      if (wasActive) {
        locateDesignerTarget(event.clientX, event.clientY);
        applyPointerDrop();
        suppressedClickTarget = drag.source;
        window.setTimeout(() => { suppressedClickTarget = null; }, 0);
        persistDraft();
      }
      if (drag.ghost) drag.ghost.remove();
      try { drag.source?.releasePointerCapture?.(event.pointerId); } catch (_) {}
      drag = null;
      clearDropMarkers();
      document.body.classList.remove("designer-dragging");
      if (wasActive) render();
    };
    document.addEventListener("pointerup", endPointerDrag, { signal: designerAbort.signal });
    document.addEventListener("pointercancel", endPointerDrag, { signal: designerAbort.signal });
    const rebuildProperties = () => {
      props.replaceChildren();
      if (!selected) { props.append(create("p", "muted", "先添加并选择一个控件")); return; }
      const addProp = (label, key, type = "text") => {
        const wrap = create("label", "designer-property"); wrap.append(create("span", "", label));
        const input = Array.isArray(type) ? document.createElement("select") : type === "textarea" ? document.createElement("textarea") : document.createElement("input");
        if (Array.isArray(type)) {
          const empty = create("option", "", type.length ? "（不绑定）" : "没有匹配的变量或函数"); empty.value = ""; input.append(empty);
          type.forEach((value) => { const option = create("option", "", value); option.value = value; input.append(option); });
          if (!type.length) input.disabled = true;
        }
        if (type === "checkbox") input.type = "checkbox";
        if (type === "number") { input.type = "number"; input.step = "any"; }
        if (type === "checkbox") input.checked = Boolean(selected.control[key]);
        else input.value = key === "itemsText" ? (selected.control.items || []).join("\n") : String(selected.control[key] ?? "");
        input.addEventListener("change", () => {
          if (key === "itemsText") selected.control.items = input.value.split(/\r?\n/);
          else if (type === "optional_number") { if(input.value.trim()==='')delete selected.control[key];else selected.control[key]=Number(input.value); }
          else selected.control[key] = type === "number" ? Number(input.value) : type === "checkbox" ? input.checked : input.value;
          const exclusive = { bind: "getter", getter: "bind", text_bind: "text_getter", text_getter: "text_bind", items_bind: "items_getter", items_getter: "items_bind", selected_bind: "selected_getter", selected_getter: "selected_bind" };
          if (exclusive[key] && input.value) selected.control[exclusive[key]] = "";
          persistDraft(); render();
        });
        wrap.append(input); props.append(wrap);
      };
      const catalog = graphBindings();
      const kind = selected.control.type;
      addProp("伸展权重", "stretch", "number");
      if (["text", "multiline", "label", "multiline_label"].includes(kind)) {
        addProp("预设文本", "preset", "textarea"); addProp("读取来源：全局 string", "bind", catalog.globals("string")); addProp("读取来源：def X()->string", "getter", catalog.functions([], "string"));
        if (["text", "multiline"].includes(kind)) { addProp("只读", "readonly", "checkbox"); addProp("文本修改回调 def X(value:string)", "callback", catalog.functions(["string"])); }
        if (["multiline", "multiline_label"].includes(kind)) { addProp("固定高度", "height", "number"); addProp("动态高度", "dynamic_height", "checkbox"); }
      } else if (kind === "button") {
        addProp("按钮预设文本", "text"); addProp("文本来源：全局 string", "text_bind", catalog.globals("string")); addProp("文本来源：def X()->string", "text_getter", catalog.functions([], "string")); addProp("点击回调 def X()", "callback", catalog.functions([]));
      } else if (kind === "checkbox") {
        addProp("显示文字", "text"); addProp("初始勾选", "preset", "checkbox"); addProp("绑定变量", "bind", catalog.globals("bool")); addProp("读取函数", "getter", catalog.functions([], "bool")); addProp("修改回调", "callback", catalog.functions(["bool"]));
      } else if (kind === "file") {
        addProp("预设路径", "preset"); addProp("绑定变量", "bind", catalog.globals("string")); addProp("修改回调", "callback", catalog.functions(["string"]));
      } else if (kind === "number") {
        addProp("最小值（可留空）", "min", "optional_number"); addProp("最大值（可留空）", "max", "optional_number"); addProp("步长（可留空）", "step", "optional_number");
        addProp("数值类型（int/float）", "number_type"); addProp("预设值", "preset", "number"); addProp("读取来源：全局变量", "bind", catalog.globals(selected.control.number_type || "float")); addProp("读取来源：无参函数", "getter", catalog.functions([], selected.control.number_type || "float")); addProp("只读", "readonly", "checkbox"); addProp("值修改回调", "callback", catalog.functions([selected.control.number_type || "float"]));
      } else if (["list", "combo"].includes(kind)) {
        addProp("预设选项（每行一项）", "itemsText", "textarea"); addProp("内容来源：全局 string[]", "items_bind", catalog.globals("string[]")); addProp("内容来源：def X()->string[]", "items_getter", catalog.functions([], "string[]")); addProp("预设选中序号", "selected", "number"); addProp("选中来源：全局 int", "selected_bind", catalog.globals("int")); addProp("选中来源：def X()->int", "selected_getter", catalog.functions([], "int")); addProp("选中回调 def X(index:int)", "callback", catalog.functions(["int"])); if (kind === "list") addProp("列表高度", "height", "number");
      }
      if (["text","multiline","number","checkbox","file","combo","list"].includes(kind)) addProp("保存/恢复参数（不触发回调）", "persist", "checkbox");
      if (kind === "button") addProp("点击前确认文本（留空不确认）", "confirm");
      const remove = create("button", "tool-button danger", "删除控件"); remove.addEventListener("click", () => { selected.row.controls.splice(selected.index, 1); selected = null; render(); }); props.append(remove);
    };
    const render = () => {
      rowsHost.replaceChildren();
      if (!draft.rows.length) rowsHost.append(create("div", "designer-empty", "先添加水平行，或把左侧控件直接拖到这里"));
      draft.rows.forEach((row, rowIndex) => {
        const host = create("div", "designer-row"); host.dataset.row = String(rowIndex);
        const head = create("div", "designer-row-head"); const title = create("span", "", `水平行 ${rowIndex + 1}`); const removeRow = create("button", "icon-button", "×"); removeRow.addEventListener("click", () => { draft.rows.splice(rowIndex, 1); selected = null; render(); }); head.append(title, removeRow); host.append(head);
        head.addEventListener("pointerdown", (event) => startPointerDrag(event, { kind: "row", rowIndex }, `水平行 ${rowIndex + 1}`));
        const controls = create("div", "designer-controls"); host.append(controls);
        row.controls.forEach((control, index) => {
          const item = create("button", "designer-control" + (selected && selected.control === control ? " selected" : ""), DESIGNER_TYPES.find((entry) => entry[0] === control.type)?.[1] || control.type);
          item.type = "button"; item.dataset.index = String(index);
          item.addEventListener("click", (event) => { if (event.currentTarget === suppressedClickTarget) return; selected = { row, rowIndex, control, index }; rebuildProperties(); render(); });
          item.addEventListener("pointerdown", (event) => startPointerDrag(event, { kind: "control", rowIndex, index }, item.textContent));
          controls.append(item);
        });
        rowsHost.append(host);
      });
      persistDraft(); rebuildProperties();
    };
    DESIGNER_TYPES.forEach(([type, label]) => {
      const item = create("button", "tool-button", label);
      item.addEventListener("pointerdown", (event) => startPointerDrag(event, { kind: "palette", type }, label));
      item.addEventListener("click", (event) => { if (event.currentTarget === suppressedClickTarget) return; if (!draft.rows.length) draft.rows.push({ controls: [] }); draft.rows[draft.rows.length - 1].controls.push(designerDefault(type)); render(); });
      palette.append(item);
    });
    addRow.addEventListener("click", () => { draft.rows.push({ controls: [] }); render(); });
    cancel.addEventListener("click", closeDialog);
    preview.addEventListener('click', async()=>{
      persistDraft();
      await invoke('open_aux_window',{kind:'preview',payload:{manifest:state.designer,source:state.source,ui:rowsConfig()}}).catch(error=>setStatus(String(error)));
    });
    build.addEventListener("click", async () => {
      let target = await invoke("pick_save_file", { kind: "plugin", suggestedName: `${id.value.trim() || "plugin"}.seplug` }).catch(() => null); if (!target) return;
      try {
        if (state.mode === "code" && state.codeChanged) syncGraphFromCodeNow();
        else syncSourceFromGraph();
        await invoke("build_plugin", { request: { path: target, manifest: { schema: 1, plugin_id: id.value.trim(), name: name.value.trim(), description: description.value.trim(), developer_mode: Boolean($("developerMode").checked), run_global_code: runGlobal.checked, calls_per_second: Number(rate.value), source_file: "main.secmd", ui_file: "ui.json" }, source: context.serializeSource?.()??state.source, ui: rowsConfig(), password: encrypt.checked ? password.value : "", unreadable: unreadable.checked } });
        closeDialog(); setStatus("插件已生成");
      } catch (error) { props.append(create("p", "dialog-error", error && error.message ? error.message : String(error))); }
    });
    render();
    detachAI=globalThis.SECMDDesignerAI.attach(state,{selection:()=>selected?{row:selected.rowIndex,control:selected.index}:null,update:()=>{
      const d=globalThis.SECMDDesignerAI.design(state);name.value=d.name;description.value=d.description;id.value=d.plugin_id;runGlobal.checked=d.run_global_code;rate.value=String(d.calls_per_second);draft.rows=structuredClone(d.ui.rows);selected=null;render();
    }});
    aiMount=globalThis.SECMDCodingPanel?.mountDesigner(state,workspace);aiButton.onclick=()=>aiMount?.toggle();
  }


    showPluginDesigner();
  }};
})(globalThis);
