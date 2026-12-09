# Changelog

本專案依循 [Keep a Changelog](https://keepachangelog.com/zh-TW/1.1.0/) 格式與 [SemVer 2.0.0](docs/VERSIONING.md) 版本命名規則。

## [0.1.0-beta.2] - 2026-12-09

確立 **Shader Platform ABI v2** 凍結對外抽象邊界與相容性軟體防護、全面修復水體進入卡頓／玻璃反射／高解析實體陰影／Dusk 色調與效能瓶頸，讓引擎與光影包開發徹底解耦。

### Metality Engine (`metality-mc26.3-0.1.0-beta.2.jar`)
- **對外光影平台邊界凍結（Shader Platform ABI v2）**：
  - 建立 `SHADER_ABI = 2` 凍結契約（見 [docs/SHADER_ABI.md](docs/SHADER_ABI.md)）：所有 `.slang` 光影全面改採 `metality_*` 標準原語（叢集光源、CSM 級聯／實體陰影貼圖、體素與輔助高度圖、能力旗標與特化常數查詢）存取引擎資源，`pack.ts` 透過 `pipeline.shaderAbiVersion` / `pipeline.engineVersion` / `pipeline.hasCapability(...)` 查詢能力，`:api` 公開介面維持凍結於 `0.1.0-beta.1`。
  - 實作 **三層軟體相容性防護**（Java Core `ShaderPackCompatibility` + 遊戲內 UI 提示與阻擋 + Native C++ `metality_pack_load_directory` 強制驗證），自動攔截並提示玩家勿將 Beta 1 舊包與 Beta 2+ 引擎混用。
  - 新增自動化靜態不變性檢查（`scripts/verify_abi_contract.sh` 與 `ShaderAbiContractTest`），禁止官方光影包直接硬編碼引擎內部緩衝區偏移。
- **高解析實體陰影貼圖與即時體節點重建**：新增 `2048×2048` 真實模型實體陰影貼圖通道與穩定的主／近景／遠景陰影級聯；修復人物皮膚在玻璃反射中缺失（僅剩手持物與披風）的幾何抽出缺陷，以及跳躍時反射白色殘影（TAA／歷史緩衝區鬼影）。
- **水體／岩漿進入 5–10 秒卡頓根除**：於背景預編譯水下與岩漿下 PSO 特化變體，切換進入流體零停頓。
- **玻璃反射、斜線裂縫與視角消失修復**：修正遠距離玻璃反射出現斜向切線、特定視角下反射突然消失、極近距離誤觸發反射，以及遠距離反射截斷呈現上蠟感等問題。
- **Legacy Iris / Complementary 光影相容橋接與 RenderPearl 優化**：大幅擴充 Iris 舊版光影前處理器與屬性選項解析，優化 Pass 級緩衝區綁定與 Frame Pacing。
- **專案官方網站與版本解耦機制**：新增 `website/` 與 GitHub Pages / CurseForge 發版流程，`api_version` 與 `mod_version` 正式解耦。

### Meteor Dusk (`meteor-dusk-0.1.0-beta.2.zip`)
- **全面轉移至 ABI v2**：宣告 `"shaderAbi": 2` 與 `"engineMinVersion": "0.1.0-beta.2"`，全檔案零直接緩衝區偏移讀取並於 `pack.ts` 加入 `pipeline.hasCapability(...)` 防護。
- **色調平衡、明暗對比與屋簷陰影修正**：解決畫面整體過亮問題，抑制地板／牆壁陰影條紋與展示框地圖青色過曝，使室內外曝光與陰影層次自然舒適；修復高空跳下時的陰影劇變與陰影疊加發黑偽影。
- **遠距反射一致性**：補足遠景反光體與玻璃倒影表現，消除走近時玻璃突然亮起的不自然過渡。
- **效能顯著提升（Apple M4 Max 實測）**：`3024×1842` HIGH 達 **171.1 FPS**、ULTRA 達 **143.7 FPS**、4K UHD 達 **135.6 FPS**、64-Section 洞窟達 **132.2 FPS**；`3200×1800` ULTRA Day+Game 達 **115.2 FPS (`4.61 ms` GPU)**、Cave+Game 達 **103.7 FPS (`5.89 ms` GPU)**。

### Meteor Zenith (`meteor-zenith-0.1.0-beta.2.zip`)
- **全面轉移至 ABI v2**：宣告 `"shaderAbi": 2` 與 `"engineMinVersion": "0.1.0-beta.2"`，與 Meteor Dusk 保持 `shaders/lib/` **100% 位元組一致**，全檔案零直接緩衝區偏移讀取。
- **光追玻璃與水面反射修復**：修復玻璃斜切偽影、人物跳動白色殘影、特定角度無倒影與進入流體卡頓問題。
- **效能提升（Apple M4 Max 實測）**：`3200×1800` ULTRA Day+Game 達 **79.1 FPS**、Cave+Game 達 **66.0 FPS**。

## [0.1.0-beta.1] - 2026-11-25

第一個完整功能與畫質打磨里程碑（由 `0.1.0-alpha` 正式晉升為 Beta）。

### Metality Engine (`metality-mc26.3-0.1.0-beta.1.jar`)
- **Apple Silicon 原生 Metal 3/4 渲染後端**：完整實作 Minecraft 26.3 RenderPearl Metal 後端、UMA 零拷貝區塊管線、ARM NEON 16-Byte Quad-Pulling Mesher、GPU ICB 剔除與 MetalFX 超解析度／去噪。
- **引擎級連體玻璃（Connected Glass）**：純引擎端實作程序化 47-tile 原生圖集 CTM 與玻璃片內部邊條剔除（支援全 35 種玻璃方塊與玻璃片、Fabric Indigo 與原版雙路徑、材質包邊框自適應、`F3+T` 熱重載，並於 Video Settings Engine 分頁提供即時開關）。
- **低畫質水體一致性**：移除原生水體隱藏與光影水體開關的耦合，確保 LOW 模式亦呈現物理衰減水體且切換設定不觸發區塊重載。
- **洞窟 CSM 漏光修復**：原生 CSM 光柵化改為雙面繪製（`MTLCullModeNone`）並修正近太陽面裁切，徹底阻斷深層洞窟 `-Y` 天花板太陽光漏光；修正 6 幀快取 Cascade 1 轉頭閃爍。
- **模組隔離**：`:api` 與 `:core` 維持零 `net/minecraft/` 與 `com/mojang/` 依賴。

### Meteor Dusk (`meteor-dusk-0.1.0-beta.1.zip`)
- **高效能非光追管線**：2-Cascade PCSS 軟陰影、1.0x 全解析度銳利生物陰影、多方向 GTAO ＋ SSGI 與 `1-2-1` 二項式濾波，於 Apple M4 Max Retina `3024×1842` ULTRA 達 **~200 FPS (`4.99 ms`)**。
- **柔和點光源系統**：移除 `ndL <= 0.12` 圓形斷層光環，導入世界空間解析軟半影體素 DDA 與更溫潤的火把／熔岩／發光地衣衰減曲線，並修復洞穴熔岩瀑布閃爍與邊緣亮框異常。
- **密閉室內與洞窟防漏光**：實作屋頂下方 4 方向體素出屋頂開闊度偵測與屋頂內陽光漏光防護，密閉石英空間不再過亮。
- **天空、體積光與夜景**：`RGBA16F` 天空／光束貼圖、FP32 AgX 色調映射、1.0x 無極點奇異銀河與極光、月光夜雲，以及修復薄玻璃片體積光束異常。

### Meteor Zenith (`meteor-zenith-0.1.0-beta.1.zip`)
- **硬體光追管線**：Apple M3–M5 Metal Hardware BVH（M1–M2 自動降級至 512×128×512 體素 DDA）、1-Bounce 彩色全域光照、時域累積與 À-Trous 降噪，於 Apple M4 Max Retina `3024×1842` ULTRA 達 **~144 FPS (`7.01 ms`)**。
- **與 Meteor Dusk 100% 共享核心美學**：天空、體積雲、體積光、FP32 AgX 色調映射、平衡日照／月光亮度、深水 Beer-Lambert 衰減與 1.0x 銳利生物陰影完全同步。
