(() => {
  "use strict";

  const setText = (id, value) => {
    const node = document.getElementById(id);
    if (node) node.textContent = String(value ?? "");
  };

  function render(data) {
    if (data?.error) {
      document.getElementById("actorName")?.removeAttribute("data-runtime-value");
      setText("actorName", "Actor 卡片已开启");
      setText("localizedName", String(data.error || "DLL 准星查询失败"));
      setText("distance", "距离: --");
      setText("classIndex", "等待下一次准星查询");
      return;
    }
    if (data?.waiting || !data?.hit) {
      document.getElementById("actorName")?.removeAttribute("data-runtime-value");
      setText("actorName", "Actor 卡片已开启");
      setText("localizedName", "准星指向 Actor 后显示信息");
      setText("distance", "距离: --");
      setText("classIndex", "");
      return;
    }
    const distance = Number(data.distance || 0);
    document.getElementById("actorName")?.setAttribute("data-runtime-value", "true");
    setText("actorName", data.actor_display_name || "");
    setText("localizedName", data.localized_name || "未知Actor");
    setText("distance", data.distance_text || `距离: ${Number.isFinite(distance) ? distance : 0}`);
    setText("classIndex", data.class_index_text || "");
  }

  document.addEventListener("DOMContentLoaded", () => {
    render({ waiting: true });
    window.__TAURI__?.event?.listen?.("actor-card-update", (event) => render(event?.payload || {}));
  });
})();
