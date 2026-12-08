(() => {
  'use strict';

  const i18n = {
    en: {
      'nav.engine': 'Engine',
      'nav.shaders': 'Meteor Shader',
      'nav.gallery': 'Gallery',
      'nav.performance': 'Performance',
      'nav.install': 'Install',
      'hero.subtitle': 'Native Apple Metal rendering for Minecraft 26.3. Higher frame rates, cooler thermals, built-in Connected Glass, and ray-traced shaders.',
      'hero.ctaCurse': 'Download on CurseForge',
      'hero.ctaGithub': 'GitHub Releases',
      'engine.heading': 'Built on Metal, not OpenGL',
      'engine.summary': "Metality replaces Minecraft's legacy OpenGL layer with a native Apple Silicon Metal 3/4 pipeline, pairing an UMA zero-copy chunk architecture, ARM NEON 16-byte quad-pulling mesher, and GPU ICB culling with dual-sided cascade shadow rasterization that stops deep cave light leaks.",
      'engine.f1.title': 'Native Metal Rendering',
      'engine.f1.desc': 'Runs directly on Apple Silicon GPUs for faster frame pacing and lower battery drain on macOS 15 or newer.',
      'engine.f2.title': 'Built-in Connected Glass',
      'engine.f2.desc': 'Procedural 47-tile CTM and inner-edge pane culling across all 35 glass blocks and panes, adapting to custom resource packs with F3+T hot reload.',
      'engine.f3.title': 'MetalFX Upscaling',
      'engine.f3.desc': 'Spatial and temporal MetalFX reconstruction keeps Retina displays sharp while pushing frame rates higher.',
      'engine.f4.title': 'Modern Shader Packs',
      'engine.f4.desc': 'Built for Meteor Dusk and Meteor Zenith alongside compatible Iris and Aperture shader packs.',
      'engine.caption': 'Connected stained glass and colored ray-traced light transmission in Meteor Zenith.',
      'shader.heading': 'Two editions, one sky',
      'shader.intro': 'Meteor Shader shares its RGBA16F volumetric clouds, FP32 AgX tonemapping, full-resolution Milky Way, northern aurora, and four presets (LOW, MEDIUM, HIGH, ULTRA) across two tailored rendering paths.',
      'shader.spec.hardware': 'Recommended Mac',
      'shader.spec.lighting': 'Lighting & Shadows',
      'shader.spec.water': 'Water & Interiors',
      'shader.ctaCurse': 'Download on CurseForge',
      'shader.ctaGithub': 'GitHub Releases',
      'shader.dusk.stat': '~200 FPS (4.99 ms) at 3024×1842 ULTRA on M4 Max',
      'shader.dusk.desc': 'Lightweight rasterized pipeline built for M1 and M2 Macs or maximum frame rate on higher tiers. Combines 2-cascade texel-snapped PCSS shadows, crisp 1.0x entity shadows, multi-direction GTAO + SSGI, and hierarchical screen-space reflections.',
      'shader.dusk.hardware': 'Apple M1 / M2 or max FPS',
      'shader.dusk.lighting': '2-Cascade PCSS, GTAO + SSGI, analytical soft-penumbra DDA point lights',
      'shader.dusk.water': 'Hierarchical SSR, Beer-Lambert depth tint, sealed-room sky openness guard',
      'shader.dusk.caption': 'Meteor Dusk: northern aurora and balanced moonlight over open terrain.',
      'shader.zenith.stat': '~144 FPS (7.01 ms) at 3024×1842 ULTRA on M4 Max',
      'shader.zenith.desc': 'Hardware ray-traced pipeline powered by Apple M3 to M5 Metal BVH acceleration with automatic 512×128×512 voxel DDA fallback on M1 and M2. Delivers 1-bounce colored global illumination, temporal accumulation, and À-Trous denoising.',
      'shader.zenith.hardware': 'Apple M3–M5 HWRT (M1–M2 Voxel DDA fallback)',
      'shader.zenith.lighting': '1-bounce colored GI, hardware BVH, temporal + À-Trous denoiser',
      'shader.zenith.water': '3D ray-traced water refraction, caustics, and deep-water attenuation',
      'shader.zenith.caption': 'Meteor Zenith: ray-traced ocean reflections and RGBA16F volumetric clouds.',
      'gallery.heading': 'Captured in-game on Apple Silicon',
      'gallery.subtitle': 'Every frame below comes straight from Minecraft 26.3 running on Metality Engine. Select any frame to inspect it at full resolution.',
      'gal.zenithOcean': 'Meteor Zenith · Ocean reflection & volumetric clouds',
      'gal.duskMilkyway': 'Meteor Dusk · 1.0x Milky Way & shooting stars',
      'gal.zenithWaterfall': 'Meteor Zenith · Ray-traced water refraction & lava',
      'gal.duskChambers': 'Meteor Dusk · Trial Chambers PBR copper',
      'gal.zenithLantern': 'Meteor Zenith · 1-bounce colored GI & soul lantern',
      'gal.duskAmethyst': 'Meteor Dusk · Amethyst geode crystal glow',
      'gal.duskMonument': 'Meteor Dusk · Beer-Lambert ocean monument',
      'gal.duskEndDragon': 'Meteor Dusk · The End Gargantua black hole',
      'gal.duskLavaCave': 'Meteor Dusk · Soft-penumbra cave lava fall',
      'gal.duskNether': 'Meteor Dusk · Volumetric Nether atmosphere',
      'gal.duskSoulsand': 'Meteor Dusk · Soulsand Valley cyan mist',
      'gal.duskOcean': 'Meteor Dusk · Sunlit ocean waves & reflections',
      'gal.duskEndChorus': 'Meteor Dusk · Chorus islands in The End',
      'gal.zenithCorridor': 'Meteor Zenith · Stained glass light transmission',
      'perf.heading': 'Measured frame rates across every dimension',
      'perf.subtitle': 'Pipelined 17-pass GPU frame rates at 1920×1080 alongside native Retina 3024×1842 ULTRA gameplay on Apple M4 Max.',
      'perf.sc1': 'Overworld Clear Day',
      'perf.sc2': 'Golden Sunset (Godrays)',
      'perf.sc3': 'Night (Aurora & Milky Way)',
      'perf.sc4': 'Rain Storm (Puddles & Ripples)',
      'perf.sc5': 'Water & Caustics Stress',
      'perf.sc6': 'Cave (Ores & Stained Glass)',
      'perf.sc7': 'The Nether (Volumetric)',
      'perf.sc8': 'The End (Gargantua Black Hole)',
      'perf.footnote': 'Source: Metality native engine benchmark harness (1920×1080 17-pass pipeline, Apple M4 Max) and v0.1.0-beta.1 release benchmarks at 3024×1842 ULTRA.',
      'install.heading': 'Ready in three steps',
      'install.subtitle': 'Requires an Apple Silicon Mac (M1 to M5), macOS 15.0 or newer, Minecraft 26.3, Fabric Loader 0.19.5+, Fabric API, and Java 25.',
      'install.s1.title': 'Install Metality Engine',
      'install.s1.desc': 'Download the latest Metality Engine JAR from CurseForge or GitHub Releases and place it in your Minecraft mods folder alongside Fabric API.',
      'install.s2.title': 'Add Meteor Shader',
      'install.s2.desc': 'Download Meteor Dusk or Meteor Zenith from CurseForge or the Meteor Shader Releases page and drop the zip file into your shaderpacks folder or drag it onto the game window.',
      'install.s3.title': 'Configure in Video Settings',
      'install.s3.desc': 'Launch Minecraft 26.3, open Video Settings to toggle MetalFX upscaling or Connected Glass, and press O to pick your shader pack and preset.',
      'footer.versions': 'Metality Engine v0.1.0-beta.2 · Meteor Shader v0.1.0-beta.1 · Minecraft 26.3 (Fabric)',
      'footer.changelog': 'Changelog',
      'footer.license': 'Apache-2.0 License'
    },
    zh: {
      'nav.engine': '渲染引擎',
      'nav.shaders': 'Meteor 光影',
      'nav.gallery': '實機截圖',
      'nav.performance': '效能實測',
      'nav.install': '安裝教學',
      'hero.subtitle': '專為 Minecraft 26.3 打造的 Apple Silicon 原生 Metal 渲染引擎。更高幀率、更低發熱，內建連體玻璃與硬體光追光影支援。',
      'hero.ctaCurse': '於 CurseForge 下載',
      'hero.ctaGithub': 'GitHub Releases',
      'engine.heading': '原生 Metal 架構，告別 OpenGL',
      'engine.summary': 'Metality 以 Apple Silicon 原生 Metal 3/4 管線取代舊版 OpenGL，結合 UMA 零拷貝區塊架構、ARM NEON 16-Byte Quad-Pulling Mesher、GPU ICB 剔除與雙面級聯陰影光柵化，徹底阻斷深層洞窟漏光。',
      'engine.f1.title': 'Apple Silicon 原生 Metal 渲染',
      'engine.f1.desc': '直接執行於 Apple Silicon GPU，在 macOS 15 或更新版本提供更穩定的幀生成時間與更低耗電。',
      'engine.f2.title': '引擎級連體玻璃 (Connected Glass)',
      'engine.f2.desc': '純引擎端 47-tile CTM 與玻璃片內部邊條剔除，完整支援 35 種玻璃方塊與玻璃片，並自適應材質包與 F3+T 熱重載。',
      'engine.f3.title': 'MetalFX 超解析度重建',
      'engine.f3.desc': '整合空間與時域 MetalFX 升頻與去噪，在 Retina 高解析度螢幕下兼顧銳利畫質與高幀率。',
      'engine.f4.title': '現代光影包相容性',
      'engine.f4.desc': '專為官方 Meteor Dusk 與 Meteor Zenith 打造，並支援相容的 Iris 與 Aperture 光影包。',
      'engine.caption': 'Meteor Zenith 下的連體彩色玻璃片與彩色光追透射光束。',
      'shader.heading': '雙版本光影，同一片星空',
      'shader.intro': 'Meteor Shader 全系列共享 RGBA16F 體積雲、FP32 AgX 色調映射、1.0x 全解析度銀河與極光，以及 LOW / MEDIUM / HIGH / ULTRA 四段畫質預設。',
      'shader.spec.hardware': '推薦機型',
      'shader.spec.lighting': '光照與陰影',
      'shader.spec.water': '水體與室內',
      'shader.ctaCurse': '於 CurseForge 下載',
      'shader.ctaGithub': 'GitHub Releases',
      'shader.dusk.stat': 'M4 Max Retina 3024×1842 ULTRA 約 200 FPS (4.99 ms)',
      'shader.dusk.desc': '專為 M1 / M2 或追求極限高幀率的玩家設計。整合 2-Cascade 紋素對齊 PCSS 軟陰影、1.0x 銳利生物陰影、多方向 GTAO + SSGI 與階層式螢幕空間反射。',
      'shader.dusk.hardware': 'Apple M1 / M2 或追求最高 FPS',
      'shader.dusk.lighting': '2-Cascade PCSS、GTAO + SSGI、世界空間解析軟半影體素點光源',
      'shader.dusk.water': '階層式 SSR 反射、深水 Beer-Lambert 衰減、密閉屋頂防漏光防護',
      'shader.dusk.caption': 'Meteor Dusk：開闊地形上的極光與平衡月光照明。',
      'shader.zenith.stat': 'M4 Max Retina 3024×1842 ULTRA 約 144 FPS (7.01 ms)',
      'shader.zenith.desc': '支援 Apple M3 至 M5 Metal 硬體 BVH 光追（M1 / M2 自動降級至 512×128×512 體素 DDA），提供 1-Bounce 彩色全域光照、時域累積與 À-Trous 降噪。',
      'shader.zenith.hardware': 'Apple M3–M5 硬體光追（M1–M2 自動切換體素 DDA）',
      'shader.zenith.lighting': '1-Bounce 彩色全域光照、硬體 BVH、時域累積與 À-Trous 降噪',
      'shader.zenith.water': '3D 光追水體折射、焦散光斑與全畫質深水物理衰減',
      'shader.zenith.caption': 'Meteor Zenith：硬體光追海洋倒影與 RGBA16F 體積雲。',
      'gallery.heading': 'Apple Silicon 實機渲染截圖',
      'gallery.subtitle': '以下畫面皆直接擷取自運行 Metality Engine 的 Minecraft 26.3 實機環境，點擊任一張圖片即可檢視高解析度細節。',
      'gal.zenithOcean': 'Meteor Zenith · 海洋光追倒影與體積雲',
      'gal.duskMilkyway': 'Meteor Dusk · 1.0x 銀河與流星夜空',
      'gal.zenithWaterfall': 'Meteor Zenith · 洞窟瀑布折射與熔岩反射',
      'gal.duskChambers': 'Meteor Dusk · 試煉密室 PBR 銅塊反射',
      'gal.zenithLantern': 'Meteor Zenith · 1-Bounce 彩色全域光照與靈魂燈籠',
      'gal.duskAmethyst': 'Meteor Dusk · 紫水晶洞穴晶簇輝光',
      'gal.duskMonument': 'Meteor Dusk · 深水 Beer-Lambert 海底神殿',
      'gal.duskEndDragon': 'Meteor Dusk · 終界 Gargantua 黑洞與終界龍',
      'gal.duskLavaCave': 'Meteor Dusk · 柔邊點光源洞窟熔岩瀑布',
      'gal.duskNether': 'Meteor Dusk · 地獄體積霧氣氛圍',
      'gal.duskSoulsand': 'Meteor Dusk · 靈魂砂谷青藍靈魂火氛圍',
      'gal.duskOcean': 'Meteor Dusk · 晴日海浪與水面反射',
      'gal.duskEndChorus': 'Meteor Dusk · 終界紫頌林與黑洞天際',
      'gal.zenithCorridor': 'Meteor Zenith · 彩色玻璃透射光影長廊',
      'perf.heading': '跨維度與全場景實測幀率',
      'perf.subtitle': 'Apple M4 Max 於 1920×1080 17-Pass 管線測試下之管線化幀率，以及 3024×1842 Retina ULTRA 實機效能。',
      'perf.sc1': '主世界晴天 (Overworld Day)',
      'perf.sc2': '日落體積光束 (Golden Sunset)',
      'perf.sc3': '極光與銀河夜景 (Night)',
      'perf.sc4': '雨天積水波紋 (Rain Storm)',
      'perf.sc5': '水體焦散與瀑布壓力測試',
      'perf.sc6': '洞窟礦石與彩色玻璃',
      'perf.sc7': '地獄體積光照 (The Nether)',
      'perf.sc8': '終界黑洞天際 (The End)',
      'perf.footnote': '數據來源：Metality 原生引擎 17-Pass 基準測試框架（1920×1080，Apple M4 Max）與 v0.1.0-beta.1 3024×1842 ULTRA 實測紀錄。',
      'install.heading': '三步驟完成安裝',
      'install.subtitle': '需要 Apple Silicon Mac（M1 至 M5）、macOS 15.0 或更新版本、Minecraft 26.3、Fabric Loader 0.19.5+、Fabric API 與 Java 25。',
      'install.s1.title': '安裝 Metality Engine',
      'install.s1.desc': '從 CurseForge 或 GitHub Releases 下載最新版 Metality Engine JAR，並與 Fabric API 一同放入 Minecraft 的 mods 資料夾。',
      'install.s2.title': '加入 Meteor Shader 光影包',
      'install.s2.desc': '從 CurseForge 或 Meteor Shader Releases 下載 Meteor Dusk 或 Meteor Zenith 壓縮檔，放入 shaderpacks 資料夾或直接拖曳至遊戲視窗。',
      'install.s3.title': '於顯示設定啟用調整',
      'install.s3.desc': '啟動 Minecraft 26.3，於 Video Settings 開關 MetalFX 升頻或連體玻璃，並按下快速鍵 O 切換光影包與畫質預設。',
      'footer.versions': 'Metality Engine v0.1.0-beta.2 · Meteor Shader v0.1.0-beta.1 · Minecraft 26.3 (Fabric)',
      'footer.changelog': '更新日誌',
      'footer.license': 'Apache-2.0 授權條款'
    }
  };

  let currentLang = 'en';
  let currentEdition = 'dusk';

  const editionImages = {
    dusk: {
      src: 'assets/img/dusk-aurora.webp',
      srcset: 'assets/img/dusk-aurora-sm.webp 800w, assets/img/dusk-aurora.webp 1920w',
      alt: 'Meteor Dusk rendering northern aurora and stars above a Minecraft landscape',
      icon: 'assets/img/meteor-icon.webp'
    },
    zenith: {
      src: 'assets/img/zenith-ocean.webp',
      srcset: 'assets/img/zenith-ocean-sm.webp 800w, assets/img/zenith-ocean.webp 1920w',
      alt: 'Meteor Zenith rendering ocean reflections and volumetric clouds',
      icon: 'assets/img/zenith-icon.webp'
    }
  };

  function applyLanguage(lang) {
    currentLang = lang === 'zh' ? 'zh' : 'en';
    document.documentElement.lang = currentLang === 'zh' ? 'zh-Hant' : 'en';
    const dict = i18n[currentLang];
    document.querySelectorAll('[data-i18n]').forEach((el) => {
      const key = el.getAttribute('data-i18n');
      if (dict[key]) {
        el.textContent = dict[key];
      }
    });
    const radio = document.getElementById(currentLang === 'zh' ? 'lang-zh' : 'lang-en');
    if (radio) radio.checked = true;
    applyEdition(currentEdition);
    try {
      localStorage.setItem('metality-lang', currentLang);
    } catch (_) {}
  }

  function applyEdition(edition) {
    currentEdition = edition === 'zenith' ? 'zenith' : 'dusk';
    const dict = i18n[currentLang];
    const nameEl = document.getElementById('edition-name');
    const statEl = document.getElementById('edition-stat');
    const descEl = document.getElementById('edition-desc');
    const hwEl = document.getElementById('spec-hardware');
    const lightEl = document.getElementById('spec-lighting');
    const waterEl = document.getElementById('spec-water');
    const imgEl = document.getElementById('shader-img');
    const iconEl = document.getElementById('shader-icon');
    const capEl = document.getElementById('shader-img-caption');

    if (nameEl) nameEl.textContent = currentEdition === 'zenith' ? 'Meteor Zenith' : 'Meteor Dusk';
    if (statEl) statEl.textContent = dict[`shader.${currentEdition}.stat`];
    if (descEl) descEl.textContent = dict[`shader.${currentEdition}.desc`];
    if (hwEl) hwEl.textContent = dict[`shader.${currentEdition}.hardware`];
    if (lightEl) lightEl.textContent = dict[`shader.${currentEdition}.lighting`];
    if (waterEl) waterEl.textContent = dict[`shader.${currentEdition}.water`];
    if (capEl) capEl.textContent = dict[`shader.${currentEdition}.caption`];

    if (imgEl || iconEl) {
      const media = editionImages[currentEdition];
      if (imgEl && imgEl.getAttribute('src') !== media.src) {
        imgEl.setAttribute('src', media.src);
        imgEl.setAttribute('srcset', media.srcset);
        imgEl.setAttribute('alt', media.alt);
      }
      if (iconEl && iconEl.getAttribute('src') !== media.icon) {
        iconEl.setAttribute('src', media.icon);
      }
    }
  }

  // Init language
  let savedLang = null;
  try {
    savedLang = localStorage.getItem('metality-lang');
  } catch (_) {}
  const initialLang = savedLang || (navigator.language && navigator.language.toLowerCase().startsWith('zh') ? 'zh' : 'en');
  applyLanguage(initialLang);

  document.querySelectorAll('input[name="lang"]').forEach((input) => {
    input.addEventListener('change', (e) => applyLanguage(e.target.value));
  });

  document.querySelectorAll('input[name="edition"]').forEach((input) => {
    input.addEventListener('change', (e) => applyEdition(e.target.value));
  });

  // Header scroll state
  const header = document.getElementById('site-header');
  const updateHeaderScroll = () => {
    if (!header) return;
    header.classList.toggle('is-scrolled', window.scrollY > 36);
  };
  updateHeaderScroll();
  window.addEventListener('scroll', updateHeaderScroll, { passive: true });

  // Mobile menu
  const menuBtn = document.getElementById('menu-toggle');
  const drawer = document.getElementById('mobile-drawer');
  if (menuBtn && drawer) {
    menuBtn.addEventListener('click', () => {
      const open = drawer.hasAttribute('hidden');
      if (open) {
        drawer.removeAttribute('hidden');
      } else {
        drawer.setAttribute('hidden', '');
      }
      if (header) header.classList.toggle('is-menu-open', open);
      menuBtn.setAttribute('aria-expanded', String(open));
    });
    drawer.querySelectorAll('a').forEach((link) => {
      link.addEventListener('click', () => {
        drawer.setAttribute('hidden', '');
        if (header) header.classList.remove('is-menu-open');
        menuBtn.setAttribute('aria-expanded', 'false');
      });
    });
  }

  // Benchmark chart reveal
  const chart = document.getElementById('bench-chart');
  if (chart) {
    if ('IntersectionObserver' in window) {
      const chartObs = new IntersectionObserver(
        (entries) => {
          entries.forEach((entry) => {
            if (entry.isIntersecting) {
              chart.classList.add('is-visible');
              chartObs.disconnect();
            }
          });
        },
        { threshold: 0.15 }
      );
      chartObs.observe(chart);
    } else {
      chart.classList.add('is-visible');
    }
  }

  // Lightbox
  const galleryCards = Array.from(document.querySelectorAll('.gallery-card'));
  const lightbox = document.getElementById('lightbox');
  const lbImg = document.getElementById('lightbox-img');
  const lbCaption = document.getElementById('lightbox-caption');
  const lbClose = document.getElementById('lightbox-close');
  const lbPrev = document.getElementById('lightbox-prev');
  const lbNext = document.getElementById('lightbox-next');
  let activeIndex = -1;
  let lastTrigger = null;

  function showLightbox(index) {
    if (!lightbox || !lbImg || !lbCaption) return;
    activeIndex = (index + galleryCards.length) % galleryCards.length;
    const card = galleryCards[activeIndex];
    const fullSrc = card.getAttribute('data-full');
    const capKey = card.getAttribute('data-caption-key');
    const imgChild = card.querySelector('img');
    lbImg.src = fullSrc;
    lbImg.alt = imgChild ? imgChild.alt : '';
    lbCaption.textContent = i18n[currentLang][capKey] || '';
    lightbox.removeAttribute('hidden');
    document.body.style.overflow = 'hidden';
    if (lbClose) lbClose.focus();
  }

  function closeLightbox() {
    if (!lightbox) return;
    lightbox.setAttribute('hidden', '');
    document.body.style.overflow = '';
    if (lastTrigger) {
      lastTrigger.focus();
      lastTrigger = null;
    }
  }

  galleryCards.forEach((card, idx) => {
    card.addEventListener('click', () => {
      lastTrigger = card;
      showLightbox(idx);
    });
  });

  if (lbClose) lbClose.addEventListener('click', closeLightbox);
  if (lbPrev) lbPrev.addEventListener('click', () => showLightbox(activeIndex - 1));
  if (lbNext) lbNext.addEventListener('click', () => showLightbox(activeIndex + 1));

  if (lightbox) {
    lightbox.addEventListener('click', (e) => {
      if (e.target === lightbox) closeLightbox();
    });
  }

  document.addEventListener('keydown', (e) => {
    if (!lightbox || lightbox.hasAttribute('hidden')) return;
    if (e.key === 'Escape') closeLightbox();
    if (e.key === 'ArrowLeft') showLightbox(activeIndex - 1);
    if (e.key === 'ArrowRight') showLightbox(activeIndex + 1);
  });

  // Hero WebGL Pixelated Twilight & Meteor Shader
  const canvas = document.getElementById('hero-canvas');
  const hero = document.getElementById('hero');
  if (canvas && hero) {
    const gl = canvas.getContext('webgl', { alpha: false, antialias: false, powerPreference: 'low-power' });
    if (gl) {
      const vertSrc = `
        attribute vec2 aPos;
        varying vec2 vUv;
        void main() {
          vUv = aPos * 0.5 + 0.5;
          gl_Position = vec4(aPos, 0.0, 1.0);
        }
      `;
      const fragSrc = `
        precision mediump float;
        varying vec2 vUv;
        uniform vec2 uRes;
        uniform float uTime;

        float hash21(vec2 p) {
          p = fract(p * vec2(123.34, 456.21));
          p += dot(p, p + 45.32);
          return fract(p.x * p.y);
        }

        void main() {
          float aspect = uRes.x / max(uRes.y, 1.0);
          vec2 uv = vUv;

          // Twilight gradient inspired by Metality coral -> violet -> night ink
          vec3 coral = vec3(1.0, 0.369, 0.384);
          vec3 violet = vec3(0.545, 0.361, 0.965);
          vec3 skyCyan = vec3(0.353, 0.847, 1.0);
          vec3 nightInk = vec3(0.051, 0.043, 0.122);

          float diag = clamp(uv.x * 0.55 + (1.0 - uv.y) * 0.45, 0.0, 1.0);
          vec3 horizon = mix(coral * 0.72, violet * 0.78, smoothstep(0.08, 0.72, diag));
          horizon = mix(horizon, skyCyan * 0.42, smoothstep(0.55, 1.0, uv.x) * (1.0 - uv.y) * 0.45);
          vec3 col = mix(horizon, nightInk, smoothstep(0.12, 0.88, 1.0 - uv.y * 0.85));

          // Subtle drifting aurora ribbon
          float wave = sin(uv.x * 4.5 + uTime * 0.18) * 0.08 + cos(uv.x * 2.2 - uTime * 0.12) * 0.05;
          float auroraBand = exp(-pow((uv.y - 0.62 - wave) * 6.5, 2.0));
          col += vec3(0.098, 0.902, 0.651) * auroraBand * 0.16;

          // Quantize to subtle pixel grid for Minecraft star specks & meteor streaks
          float gridScale = 160.0;
          vec2 pGrid = floor(vec2(uv.x * aspect, uv.y) * gridScale);
          float starSeed = hash21(pGrid);
          if (starSeed > 0.992) {
            float twinkle = 0.55 + 0.45 * sin(uTime * 1.4 + starSeed * 90.0);
            col += vec3(0.95, 0.96, 1.0) * twinkle * 0.8;
          }

          // Occasional pixelated meteor streaks
          for (int i = 0; i < 3; i++) {
            float fi = float(i);
            float cycle = 7.5 + fi * 3.1;
            float t = mod(uTime * 0.9 + fi * 2.7, cycle);
            float progress = t / 2.2;
            if (progress < 1.0) {
              vec2 start = vec2((0.28 + fi * 0.27) * aspect, 0.88 - fi * 0.08);
              vec2 dir = normalize(vec2(-1.1, -0.55));
              vec2 head = start + dir * progress * 0.85;
              vec2 pixPos = pGrid / gridScale;
              vec2 rel = pixPos - head;
              float along = dot(rel, -dir);
              float perp = abs(dot(rel, vec2(-dir.y, dir.x)));
              float len = 0.14;
              if (along >= 0.0 && along < len && perp < 0.0085) {
                float fade = (1.0 - along / len) * (1.0 - progress * 0.5);
                vec3 meteorCol = mix(vec3(1.0, 0.92, 0.55), vec3(1.0, 0.48, 0.14), along / len);
                col += meteorCol * fade * 1.25;
              }
            }
          }

          gl_FragColor = vec4(col, 1.0);
        }
      `;

      function compile(type, source) {
        const shader = gl.createShader(type);
        gl.shaderSource(shader, source);
        gl.compileShader(shader);
        if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) return null;
        return shader;
      }

      const vs = compile(gl.VERTEX_SHADER, vertSrc);
      const fs = compile(gl.FRAGMENT_SHADER, fragSrc);
      if (vs && fs) {
        const prog = gl.createProgram();
        gl.attachShader(prog, vs);
        gl.attachShader(prog, fs);
        gl.linkProgram(prog);
        if (gl.getProgramParameter(prog, gl.LINK_STATUS)) {
          gl.useProgram(prog);
          const buf = gl.createBuffer();
          gl.bindBuffer(gl.ARRAY_BUFFER, buf);
          gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1, -1, 1, -1, -1, 1, 1, 1]), gl.STATIC_DRAW);
          const loc = gl.getAttribLocation(prog, 'aPos');
          gl.enableVertexAttribArray(loc);
          gl.vertexAttribPointer(loc, 2, gl.FLOAT, false, 0, 0);

          const uRes = gl.getUniformLocation(prog, 'uRes');
          const uTime = gl.getUniformLocation(prog, 'uTime');
          const reduceMotion = window.matchMedia && window.matchMedia('(prefers-reduced-motion: reduce)').matches;
          let rafId = 0;
          let heroVisible = true;
          const startTime = performance.now();

          function resize() {
            const dpr = Math.min(window.devicePixelRatio || 1, 1.5);
            const w = Math.max(1, Math.floor(canvas.clientWidth * dpr));
            const h = Math.max(1, Math.floor(canvas.clientHeight * dpr));
            if (canvas.width !== w || canvas.height !== h) {
              canvas.width = w;
              canvas.height = h;
              gl.viewport(0, 0, w, h);
            }
          }

          function draw(now) {
            resize();
            gl.uniform2f(uRes, canvas.width, canvas.height);
            gl.uniform1f(uTime, reduceMotion ? 1.8 : (now - startTime) * 0.001);
            gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
            if (!reduceMotion && heroVisible) {
              rafId = requestAnimationFrame(draw);
            } else {
              rafId = 0;
            }
          }

          if ('IntersectionObserver' in window) {
            const heroObs = new IntersectionObserver((entries) => {
              heroVisible = entries[0].isIntersecting;
              if (heroVisible && !rafId && !reduceMotion) {
                rafId = requestAnimationFrame(draw);
              } else if (!heroVisible && rafId) {
                cancelAnimationFrame(rafId);
                rafId = 0;
              }
            });
            heroObs.observe(hero);
          }

          window.addEventListener('resize', () => {
            if (reduceMotion) draw(performance.now());
          }, { passive: true });

          draw(performance.now());
        }
      }
    }
  }
})();
