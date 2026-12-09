# Metality 對外介面標準與開發流程規範 (External Interface Standard — Shader Platform ABI v2)

本文件定義 **Metality Engine** 的對外平台邊界、凍結契約（Contract）以及引擎與光影包各自的開發與發版準則。

> **核心設計原則：「引擎改引擎，光影改光影」**
> 只要雙方嚴格遵守本標準，引擎內部渲染架構（Render Graph 融合、PSO 特化鍵、TBDR 排程、光線追蹤加速結構、叢集光源與陰影貼圖緩衝區排列）無論如何演進、修正 Bug 或優化效能，都不會破壞任何依 ABI v2 製作的官方或第三方光影包；光影包作者亦可獨立更新視覺效果，無需跟隨每個引擎補丁重新打包。

---

## 1. 三條凍結對外邊界（Platform Boundaries）

Metality 的對外介面由以下三個獨立且不可任意破壞的邊界組成：

| 邊界層 | 定義位置 | 版本控制鍵 | 責任說明 |
| :--- | :--- | :--- | :--- |
| **Java Engine API** | `api/` (`dev.metality.api.*`) | `gradle.properties` → `api_version` | 模組開發者與外掛實作的公開 Java 介面（凍結，除非正式升版 API）。 |
| **TypeScript Pack API + Manifest** | `sdk/src/index.ts` (`@metality/sdk`) & `pack.json` | `METALITY_SHADER_ABI_VERSION` (`shaderAbi`) | 光影包 `pack.ts` 與執行環境溝通的管道宣告、能力查詢與版本宣告介面。 |
| **Slang Shader Intrinsics (`import metality;`)** | `native/src/slang_msl_bridge.mm` | `METALITY_SHADER_ABI_CURRENT` (`2u`) | 所有 `.slang` 光影著色器存取引擎資源的標準內建函式與框架結構。 |

---

## 2. Beta 1 歷史版本說明（Legacy Archival Policy）

- **`v0.1.0-beta.1`（歷史 ABI v1）** 發布於對外標準化與相容性檢查實裝之前，屬於「已歸檔之歷史舊版」，**不支援與 Beta 2+ 混用**。
- **`v0.1.0-beta.2` 起（正式 ABI v2 基線）**：所有光影包強制採用本標準。若玩家誤裝 Beta 1 舊包，軟體防護會在編譯前直接攔截並提示玩家更新光影包；若舊版引擎誤載新版 ABI 光影包，亦會明確提示更新引擎。

---

## 3. 光影包清單標準 (`pack.json`)

所有 Aperture (`pack.ts` + `.slang`) 光影包必須於根目錄提供 `pack.json`：

```json
{
  "id": "example-pack",
  "name": "Example Shader Pack",
  "version": "1.0.0",
  "shaderAbi": 2,
  "engineMinVersion": "0.1.0-beta.2",
  "minecraftVersions": ["26.3"]
}
```

### 欄位規範

| 欄位 | 型別 | 必填 | 說明 |
| :--- | :--- | :--- | :--- |
| `id` | `string` | 建議 | 穩定且唯一的光影包識別碼（小寫英文與連字號）。 |
| `name` | `string` | 建議 | 顯示於遊戲內清單與相容性錯誤提示的可讀名稱。 |
| `version` | `string` | 建議 | 光影包自身的 SemVer 2.0.0 版本號。 |
| `shaderAbi` | `number` | **必填** | 目標 Shader Platform ABI 整數（`0.1.0-beta.2+` 為 `2`）。 |
| `engineMinVersion` | `string` | **必填** | 最低需求引擎版本（SemVer 2.0.0，例如 `"0.1.0-beta.2"`）。 |
| `engineMaxVersion` | `string` | 選填 | 僅在明確受限時使用；同一 ABI 下**不建議填寫**，以便向前相容所有未來引擎版本。 |
| `minecraftVersions` | `string[]` | 選填 | 目標 Minecraft 版本陣列（如 `["26.3"]`）。 |

### 多層軟體防護（Compatibility Guard）
1. **Java 核心層 (`core/`)**：[ShaderPackCompatibility.java](file:///Users/user/Documents/coding/metality/core/src/main/java/dev/metality/shader/ShaderPackCompatibility.java) 在掃描與載入前驗證 `shaderAbi` 與版本上下限，不相容時拋出 `IncompatibleShaderPackException`（保留原設定不覆蓋）。
2. **遊戲 UI 與啟動層 (`mod/`)**：[MetalityVideoSettingsScreen.java](file:///Users/user/Documents/coding/metality/mod/src/main/java/dev/metality/mc263/gui/MetalityVideoSettingsScreen.java) 與 [Mc263ShaderRuntime.java](file:///Users/user/Documents/coding/metality/mod/src/main/java/dev/metality/mc263/shader/Mc263ShaderRuntime.java) 標示紅色「不相容 / Incompatible」徽章、停用套用按鈕並明確指出應升級引擎或光影包。
3. **Native C++ 執行層 (`native/`)**：`metality_pack_load_directory` 在解析 `pack.ts` 與編譯 Metal PSO 前強制重驗 `pack.json`，避免外部/CLI 呼叫繞過檢查。

---

## 4. 凍結介面完整參考（Shader Platform ABI v2 Reference）

### 4.1 TypeScript Pipeline API (`pack.ts` / `@metality/sdk`)

| 符號 | 型別 / 簽名 | 用途 |
| :--- | :--- | :--- |
| `METALITY_SHADER_ABI_VERSION` | `2` | 編譯期常數，宣告當前對外 Pipeline ABI 版本。 |
| `pipeline.shaderAbiVersion` | `number` | 執行期引擎提供的 Shader ABI 版本號。 |
| `pipeline.engineVersion` | `string` | 執行期 Metality 引擎版本號字串。 |
| `pipeline.hasCapability(cap)` | `(cap: EngineCapability) => boolean` | 安全檢查引擎/硬體能力：`hardwareRayTracing`、`metalfxTemporal`、`metal4`、`clusteredLights`、`entityShadowMap`、`edr`、`specializationConstants`。 |
| `pipeline.mainDepthTex` / `solidDepthTex` / `builtinMotionVectors` | `TextureHandle` | 引擎內建深度與動作向量虛擬紋理。 |
| `pipeline.builtinSceneColor` / `builtinShadowMap` / `builtinEntityShadowMap` | `TextureHandle` | 引擎內建主畫面色彩、CSM 地形陰影與高解析實體陰影貼圖。 |

### 4.2 Slang 標準內建原語 (`import metality;`)

光影著色器**必須優先透過 `metality_*` 原語存取引擎緩衝區**，禁止直接對 `tileLightGrid[0..5]`、`shadowMatrices[0..18]`、`emissiveLights[1 + 2*i]` 或 `voxelGrid[idx >> 2]` 硬編碼記憶體位移。

#### ABI 與能力查詢
| 函式 / 常數 | 簽名 / 型別 | 用途 |
| :--- | :--- | :--- |
| `metality_shader_abi_version()` | `uint()` | 回傳當前 Shader ABI 版號 (`2u`)。 |
| `metality_has_capability(f, capBit)` | `bool(MetalityFrame, uint)` | 檢查 `METALITY_CAP_HWRT`、`METALITY_CAP_CLUSTERED_LIGHTS`、`METALITY_CAP_ENTITY_SHADOW_MAP`、`METALITY_CAP_SPEC_CONSTANTS`、`METALITY_CAP_EDR`。 |

#### 叢集光源與發光方塊 (`tileLightGrid` / `emissiveLights`)
| 函式 | 用途 |
| :--- | :--- |
| `metality_light_total_count(emissiveLights)` | 回傳鉗制後的場景動態光源總數 `[0, 2048]`。 |
| `metality_light_pos_power(emissiveLights, idx)` | 回傳 `.xyz` 相對相機位置與 `.w` 發光強度。 |
| `metality_light_color_radius(emissiveLights, idx)` | 回傳 `.rgb` 線性光色與 `.w` 影響半徑。 |
| `metality_light_cluster_offset(tileLightGrid, uv, viewZ)` | 封裝叢集標頭 `[0..5]` 與深度分片計算（隱藏 2D / 4-slice / 未來 3D Froxel 差異）。 |
| `metality_light_cluster_query(tileLightGrid, totalLights, uv, viewZ, maxCount)` | 回傳 `MetalityLightCluster { offset, count, clustered }`。 |
| `metality_light_cluster_index(tileLightGrid, cluster, localIdx)` | 取得叢集清單中第 `localIdx` 盞光源的全域索引。 |

#### 陰影貼圖 (`shadowMatrices` — CSM & Entity Shadow Map)
| 函式 | 用途 |
| :--- | :--- |
| `metality_shadow_cascade_count(shadowMatrices)` | 取得啟用的太陽/月亮級聯陰影數量。 |
| `metality_shadow_inv_resolution(shadowMatrices)` | 取得 CSM 陰影圖倒數解析度。 |
| `metality_shadow_cascade_half_extent(shadowMatrices, cascadeIdx)` | 取得級聯 `0` 或 `1` 的世界覆蓋半徑（公尺）。 |
| `metality_shadow_cascade_z_half_extent(shadowMatrices, cascadeIdx)` | 取得級聯 `0` 或 `1` 的深度範圍半徑（供接收平面斜率偏移計算）。 |
| `metality_shadow_cascade_row(shadowMatrices, cascadeIdx, rowIdx)` | 讀取級聯 `0` 或 `1` 投影矩陣第 `rowIdx` 列向量。 |
| `metality_shadow_project_cascade(shadowMatrices, cascadeIdx, relPos)` | 回傳 `(ndcX, ndcY, refDepth, active)`。 |
| `metality_shadow_has_entity_map(shadowMatrices)` | 檢查是否已綁定高解析實體陰影貼圖。 |
| `metality_shadow_entity_half_extent(shadowMatrices)` | 取得實體陰影貼圖世界覆蓋半徑。 |
| `metality_shadow_entity_z_half_extent(shadowMatrices)` | 取得實體陰影貼圖深度半徑。 |
| `metality_shadow_project_entity(shadowMatrices, relPos)` | 回傳 `(ndcX, ndcY, refDepth, invRes)`。 |
| `metality_entity_caster_count(entityShadowCasters, maxCount)` | 取得並鉗制動態實體陰影 OBB 數量。 |
| `metality_entity_caster_center_extx(entityShadowCasters, idx)` | 讀取第 `idx` 個實體 OBB 相對相機中心與 X 半軸寬。 |
| `metality_entity_caster_extyz_angles(entityShadowCasters, idx)` | 讀取第 `idx` 個實體 OBB 的 YZ 半軸寬與偏航／俯仰角。 |

#### Voxel 與 PSO 特化狀態
| 函式 | 用途 |
| :--- | :--- |
| `metality_voxel_read_byte(voxelGrid, linearIdx)` | 讀取封裝的 8-bit 體素標籤與子屬性。 |
| `metality_voxel_tag(voxelByte)` / `metality_voxel_sub(voxelByte)` | 解碼材質標籤（高 4-bit）與發光/子類型（低 4-bit）。 |
| `metality_voxel_macro_water_bit(voxelGrid, macroBitIdx)` | 查詢 8×8×8 巨集格子水體存在位元遮罩。 |
| `metality_voxel_macro_stained_glass_bit(voxelGrid, macroBitIdx)` | 查詢 8×8×8 巨集格子彩色玻璃存在位元遮罩。 |
| `metality_voxel_top_solid_opaque_y(voxelGrid, gx, gz)` | 讀取 512×512 欄位最高不透明實體與樹葉邊界世界 Y 座標。 |
| `metality_voxel_sea_water_mask(voxelGrid, vOrg, worldXZ)` | 查詢 1024×1024 遠距海平面水體位元遮罩。 |
| `metality_voxel_top_water_y(voxelGrid, gx, gz)` | 讀取 512×512 欄位最高水面世界 Y 座標。 |
| `metality_spec_or_runtime_flags(runtimeFlags)` | 優先讀取 Metal Function Constant，未定義時回退執行期旗標。 |
| `metality_spec_is_raining(f.rainStrength)` | 雨天濕潤判斷（對外穩定語意）。 |
| `metality_spec_is_submerged(f.submergedMode)` | 水下 / 岩漿內潛入狀態判斷。 |
| `metality_spec_is_overworld(f.dimensionId)` | 主世界維度判斷。 |

---

## 5. 嚴格開發與發版作業流程 (Mandatory Workflow Rules)

### 5.1 引擎開發者規則（「引擎改引擎」）
1. **向後相容（Additive-Only within ABI v2）**：
   - 在未經正式升版至 `ABI v3` 前，**嚴禁刪除、重命名或改變**任何上列 `metality_*` 原語、`MetalityFrame` 既有欄位、`pack.ts` SDK 符號或 `:api` 模組公開介面之語意。
   - 若調整引擎內部緩衝區格式（如新的光線剔除格線、陰影矩陣配置、或 Render Graph Pass 融合方式），必須同步更新 `slang_msl_bridge.mm` 內的 `metality_*` 實作作為穩定轉譯層，使既有 ABI v2 光影包無痛沿用。
2. **禁止無故修改 `:api`**：`api/` 凍結於 `api_version`，除非明確規劃 API 升版，否則 `git status --short api` 必須保持為空。

### 5.2 光影包開發者規則（「光影改光影」）
1. 必須於 `pack.json` 明確宣告 `"shaderAbi": 2` 與 `"engineMinVersion"`。
2. `pack.ts` 中若使用可選高階功能，必須透過 `pipeline.hasCapability(...)` 檢查（或保留安全退避），不可假設所有版本/硬體皆永久存在特定內部屬性。
3. `.slang` 內僅能使用 `import metality;` 所承諾的原語與標準資源型別，不可直接依賴未寫入本契約的引擎私有緩衝區欄位偏移。

### 5.3 自動化合約驗證與發版檢查關卡 (CI & Release Gate)
每次提交或執行發版前，必須通過以下自動檢查（已整合進 `scripts/release.sh`、`.github/workflows/release.yml` 及 `gradle :core:test`）：
1. `./scripts/verify_abi_contract.sh`：驗證 Gradle、CMake、Native Bridge、TypeScript SDK 與光影包 `pack.json` 之 ABI 版本、所有承諾函式符號、`pack.ts` 能力檢查、零直接緩衝區位移存取靜態掃描，及 Dusk/Zenith 共享程式庫完全一致。
2. `gradle :core:test`（包含 `ShaderAbiContractTest` 與 `ShaderPackCompatibilityTest`）。
3. `cmake --build native/build && ctest --test-dir native/build --output-on-failure`（包含 `Test X21` / `X22`）。
