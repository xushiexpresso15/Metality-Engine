(() => {
  'use strict';

  const i18n = {
    en: {
      'nav.engine': 'Engine',
      'nav.shaders': 'Meteor Shader',
      'nav.gallery': 'Gallery',
      'nav.performance': 'Performance',
      'nav.install': 'Install',
      'hero.subtitle': 'Native Apple Metal rendering for Minecraft on Mac. Higher FPS, less heat.',
      'hero.ctaCurse': 'Download on CurseForge',
      'hero.ctaGithub': 'GitHub Releases',
      'engine.heading': 'Built on Metal, not OpenGL',
      'engine.summary': "Replaces Minecraft's OpenGL with Apple Metal for smoother, cooler gameplay on Apple Silicon.",
      'engine.f1.title': 'Native Metal Rendering',
      'engine.f1.desc': "Runs directly on your Mac's GPU.",
      'engine.f2.title': 'Connected Glass',
      'engine.f2.desc': 'Glass blocks and panes join into one clean surface, with or without shaders.',
      'engine.f3.title': 'MetalFX Upscaling',
      'engine.f3.desc': 'More FPS on Retina displays while keeping the image sharp.',
      'engine.f4.title': 'Shader Pack Support',
      'engine.f4.desc': 'Works with Meteor Shader and compatible Iris shader packs.',
      'engine.caption': 'Meteor Zenith: colored light through stained glass.',
      'shader.heading': 'Two editions, one sky',
      'shader.intro': 'Two editions with the same sky, clouds and night scenery, each with LOW to ULTRA presets.',
      'shader.spec.hardware': 'Best for',
      'shader.spec.lighting': 'Highlights',
      'shader.ctaCurse': 'Download on CurseForge',
      'shader.ctaGithub': 'GitHub Releases',
      'shader.dusk.stat': '~200 FPS on M4 Max (Retina, ULTRA)',
      'shader.dusk.desc': 'Lightweight and fast. Pick this for M1 / M2 Macs or maximum FPS.',
      'shader.dusk.hardware': 'M1 / M2, or anyone chasing max FPS',
      'shader.dusk.lighting': 'Soft shadows, ambient occlusion, reflections',
      'shader.dusk.caption': 'Meteor Dusk: aurora at night.',
      'shader.zenith.stat': '~144 FPS on M4 Max (Retina, ULTRA)',
      'shader.zenith.desc': 'Ray-traced lighting and reflections. Best on M3 to M5, and still runs on M1 / M2.',
      'shader.zenith.hardware': 'M3 to M5 (M1 / M2 supported)',
      'shader.zenith.lighting': 'Ray-traced lighting, reflections and water',
      'shader.zenith.caption': 'Meteor Zenith: ocean and clouds.',
      'gallery.heading': 'Captured in-game on Apple Silicon',
      'gallery.subtitle': 'Real in-game screenshots. Click any image to enlarge.',
      'gal.zenithOcean': 'Meteor Zenith · Ocean',
      'gal.duskMilkyway': 'Meteor Dusk · Night sky',
      'gal.zenithWaterfall': 'Meteor Zenith · Cave waterfall',
      'gal.duskChambers': 'Meteor Dusk · Trial Chambers',
      'gal.zenithLantern': 'Meteor Zenith · Lantern-lit cave',
      'gal.duskAmethyst': 'Meteor Dusk · Amethyst geode',
      'gal.duskMonument': 'Meteor Dusk · Ocean monument',
      'gal.duskEndDragon': 'Meteor Dusk · The End',
      'gal.duskLavaCave': 'Meteor Dusk · Lava cave',
      'gal.duskNether': 'Meteor Dusk · Nether',
      'gal.duskSoulsand': 'Meteor Dusk · Soul Sand Valley',
      'gal.duskOcean': 'Meteor Dusk · Sunny ocean',
      'gal.duskEndChorus': 'Meteor Dusk · Chorus forest',
      'gal.zenithCorridor': 'Meteor Zenith · Stained glass',
      'perf.heading': 'Smooth in every world',
      'perf.subtitle': 'Average FPS at 1080p on Apple M4 Max.',
      'perf.sc1': 'Clear day',
      'perf.sc2': 'Sunset',
      'perf.sc3': 'Night',
      'perf.sc4': 'Rain',
      'perf.sc5': 'Water',
      'perf.sc6': 'Cave',
      'perf.sc7': 'Nether',
      'perf.sc8': 'The End',
      'perf.footnote': 'Measured on Apple M4 Max.',
      'install.heading': 'Ready in three steps',
      'install.subtitle': 'You need an Apple Silicon Mac, macOS 15+, Minecraft 26.3 with Fabric Loader and Fabric API, and Java 25.',
      'install.s1.title': 'Install Metality Engine',
      'install.s1.desc': 'Put the JAR in your mods folder together with Fabric API.',
      'install.s2.title': 'Add Meteor Shader',
      'install.s2.desc': 'Put the zip in your shaderpacks folder.',
      'install.s3.title': 'Turn it on',
      'install.s3.desc': 'In game, press O to choose a shader. MetalFX and Connected Glass are in Video Settings.',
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
      'hero.subtitle': 'Mac 專用的 Minecraft 原生 Metal 渲染引擎。更高幀率，更低發熱。',
      'hero.ctaCurse': '於 CurseForge 下載',
      'hero.ctaGithub': 'GitHub Releases',
      'engine.heading': '原生 Metal 架構，告別 OpenGL',
      'engine.summary': '以 Apple Metal 取代 OpenGL，讓 Apple Silicon Mac 玩起來更順、更不燙。',
      'engine.f1.title': '原生 Metal 渲染',
      'engine.f1.desc': '直接使用 Mac 的 GPU 運算。',
      'engine.f2.title': '連體玻璃',
      'engine.f2.desc': '玻璃方塊與玻璃片無縫相連，有沒有開光影都能用。',
      'engine.f3.title': 'MetalFX 升頻',
      'engine.f3.desc': '在 Retina 螢幕上提升幀率，畫面依然清晰。',
      'engine.f4.title': '光影包支援',
      'engine.f4.desc': '支援 Meteor 光影與相容的 Iris 光影包。',
      'engine.caption': 'Meteor Zenith：彩色玻璃透光。',
      'shader.heading': '雙版本光影，同一片星空',
      'shader.intro': '兩個版本共享相同的天空、雲與夜景，皆內建 LOW 到 ULTRA 四段畫質。',
      'shader.spec.hardware': '適合機型',
      'shader.spec.lighting': '特色',
      'shader.ctaCurse': '於 CurseForge 下載',
      'shader.ctaGithub': 'GitHub Releases',
      'shader.dusk.stat': 'M4 Max Retina ULTRA 約 200 FPS',
      'shader.dusk.desc': '輕量又快速，適合 M1 / M2 或追求最高幀率的玩家。',
      'shader.dusk.hardware': 'M1 / M2，或想要最高幀率',
      'shader.dusk.lighting': '柔和陰影、環境光遮蔽、反射',
      'shader.dusk.caption': 'Meteor Dusk：夜晚極光。',
      'shader.zenith.stat': 'M4 Max Retina ULTRA 約 144 FPS',
      'shader.zenith.desc': '光線追蹤的光照與倒影，M3 到 M5 效果最佳，M1 / M2 也能執行。',
      'shader.zenith.hardware': 'M3 到 M5（M1 / M2 也支援）',
      'shader.zenith.lighting': '光追光照、倒影與水面',
      'shader.zenith.caption': 'Meteor Zenith：海洋與雲。',
      'gallery.heading': 'Apple Silicon 實機渲染截圖',
      'gallery.subtitle': '實機遊戲截圖，點擊圖片可放大。',
      'gal.zenithOcean': 'Meteor Zenith · 海洋',
      'gal.duskMilkyway': 'Meteor Dusk · 夜空',
      'gal.zenithWaterfall': 'Meteor Zenith · 洞窟瀑布',
      'gal.duskChambers': 'Meteor Dusk · 試煉密室',
      'gal.zenithLantern': 'Meteor Zenith · 燈籠洞穴',
      'gal.duskAmethyst': 'Meteor Dusk · 紫水晶洞',
      'gal.duskMonument': 'Meteor Dusk · 海底神殿',
      'gal.duskEndDragon': 'Meteor Dusk · 終界',
      'gal.duskLavaCave': 'Meteor Dusk · 熔岩洞窟',
      'gal.duskNether': 'Meteor Dusk · 地獄',
      'gal.duskSoulsand': 'Meteor Dusk · 靈魂砂谷',
      'gal.duskOcean': 'Meteor Dusk · 晴天海面',
      'gal.duskEndChorus': 'Meteor Dusk · 紫頌林',
      'gal.zenithCorridor': 'Meteor Zenith · 彩色玻璃',
      'perf.heading': '各種場景都流暢',
      'perf.subtitle': 'Apple M4 Max、1080p 平均幀率。',
      'perf.sc1': '晴天',
      'perf.sc2': '日落',
      'perf.sc3': '夜晚',
      'perf.sc4': '雨天',
      'perf.sc5': '水域',
      'perf.sc6': '洞穴',
      'perf.sc7': '地獄',
      'perf.sc8': '終界',
      'perf.footnote': '於 Apple M4 Max 實測。',
      'install.heading': '三步驟完成安裝',
      'install.subtitle': '需要 Apple Silicon Mac、macOS 15 以上、Minecraft 26.3（Fabric Loader + Fabric API）與 Java 25。',
      'install.s1.title': '安裝 Metality Engine',
      'install.s1.desc': '把 JAR 檔和 Fabric API 一起放進 mods 資料夾。',
      'install.s2.title': '加入 Meteor Shader 光影包',
      'install.s2.desc': '把 zip 檔放進 shaderpacks 資料夾。',
      'install.s3.title': '開啟光影',
      'install.s3.desc': '進遊戲後按 O 選擇光影，MetalFX 與連體玻璃在顯示設定裡。',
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
    const imgEl = document.getElementById('shader-img');
    const iconEl = document.getElementById('shader-icon');
    const capEl = document.getElementById('shader-img-caption');

    if (nameEl) nameEl.textContent = currentEdition === 'zenith' ? 'Meteor Zenith' : 'Meteor Dusk';
    if (statEl) statEl.textContent = dict[`shader.${currentEdition}.stat`];
    if (descEl) descEl.textContent = dict[`shader.${currentEdition}.desc`];
    if (hwEl) hwEl.textContent = dict[`shader.${currentEdition}.hardware`];
    if (lightEl) lightEl.textContent = dict[`shader.${currentEdition}.lighting`];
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
