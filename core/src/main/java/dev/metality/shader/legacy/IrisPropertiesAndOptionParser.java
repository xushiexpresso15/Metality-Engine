package dev.metality.shader.legacy;

import dev.metality.api.shader.ShaderPackOption;
import dev.metality.api.shader.ShaderPackProfile;
import dev.metality.nativebridge.MetalityFFM;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * 解析 Legacy Iris / OptiFine 之 {@code shaders.properties}、{@code block.properties} 與 GLSL 選項。
 * 完整支援 TOGGLE vs VALUE 選項、條件編譯、{@code program.*.enabled}、{@code scale.*}、
 * {@code size.buffer.*}、{@code flip.*}、{@code blend.*}、{@code alphaTest.*}、{@code texture.*}、
 * {@code customTexture.*}、以及 {@code variable.*} / {@code uniform.*} 自訂運算式。
 */
public final class IrisPropertiesAndOptionParser {

    public enum OptionKind {
        TOGGLE,
        VALUE,
        CONST
    }

    public record BufferSizeSpec(
            boolean isFixed,
            float widthOrScale,
            float heightOrScale
    ) {}

    public record CustomUniformDecl(
            boolean isUniform,
            String glslType,
            String name,
            String expression
    ) {}

    public record IrisPackConfig(
            Map<String, Boolean> programEnabled,
            Map<String, Float> programScale,
            Map<Integer, BufferSizeSpec> colortexSizes,
            Map<String, Map<Integer, Boolean>> bufferFlips,
            Map<String, Integer> programBlendModes,
            Map<String, Set<Integer>> disabledColorBlendTargets,
            Map<String, Float> alphaTestThresholds,
            String noiseTexturePath,
            Map<String, String> customTextures,
            Map<String, String> stageTextureBindings,
            boolean cloudsOff,
            boolean oldLighting,
            boolean separateAo,
            boolean shadowEntities,
            boolean shadowBlockEntities,
            boolean shadowPlayer,
            boolean shadowCullingReversed,
            boolean supportsColorCorrection,
            List<CustomUniformDecl> customExpressions,
            Map<String, Integer> blockIdMap
    ) {}

    public record ParsedMetadata(
            List<ShaderPackOption> options,
            List<ShaderPackProfile> profiles,
            Set<String> sliderNames,
            Map<String, String> alphaTestRules,
            Map<String, String> effectiveDefines,
            Map<String, OptionKind> optionKinds,
            IrisPackConfig packConfig
    ) {}

    private static final Pattern DEFINE_OPTION_PATTERN = Pattern.compile(
            "^\\s*#define\\s+([A-Za-z_][A-Za-z0-9_]*)\\s+([^/\\r\\n]+?)\\s*//\\s*\\[(.*?)\\]\\s*$"
    );
    private static final Pattern DEFINE_TOGGLE_PATTERN = Pattern.compile(
            "^\\s*(//\\s*)?#define\\s+([A-Za-z_][A-Za-z0-9_]*)\\s*(?://.*)?$"
    );
    private static final Pattern CONST_OPTION_PATTERN = Pattern.compile(
            "^\\s*const\\s+(?:int|float|bool)\\s+([A-Za-z_][A-Za-z0-9_]*)\\s*=\\s*([^;]+);\\s*//\\s*\\[(.*?)\\]\\s*$"
    );
    private static final Pattern PROPS_CUSTOM_DECL = Pattern.compile(
            "^(variable|uniform)\\.([A-Za-z0-9_]+)\\.([A-Za-z_][A-Za-z0-9_]*)\\s*=\\s*(.+)$"
    );

    private IrisPropertiesAndOptionParser() {}

    public static ParsedMetadata parse(ShaderPackArchive archive, Map<String, String> overrides) {
        Map<String, String> safeOverrides = overrides != null ? overrides : Map.of();

        String rawPropsText = archive.readString("shaders/shaders.properties").orElse("");
        List<String> rawUnfolded = unfoldPropertyLines(rawPropsText);

        // Pass 1: discover profile, slider, and screen group hints from raw properties (before conditional filtering)
        Set<String> sliders = new LinkedHashSet<>();
        Map<String, String> optionScreenGroup = new LinkedHashMap<>();
        Map<String, Map<String, String>> rawProfiles = new LinkedHashMap<>();
        Map<String, String> rawAlphaTest = new LinkedHashMap<>();
        for (String line : rawUnfolded) {
            String trimmed = line.trim();
            if (trimmed.isEmpty() || trimmed.startsWith("#") || trimmed.startsWith("//")) continue;
            int eq = trimmed.indexOf('=');
            if (eq <= 0) continue;
            String key = trimmed.substring(0, eq).trim();
            String val = trimmed.substring(eq + 1).trim();
            if (key.startsWith("profile.")) {
                String profName = key.substring("profile.".length()).trim();
                Map<String, String> profMap = rawProfiles.computeIfAbsent(profName, _ -> new LinkedHashMap<>());
                parseProfileTokens(val, profMap);
            } else if ("sliders".equals(key)) {
                sliders.addAll(Arrays.stream(val.split("\\s+")).filter(s -> !s.isBlank()).toList());
            } else if (key.startsWith("screen.")) {
                String group = key.substring("screen.".length()).trim();
                for (String tok : val.split("\\s+")) {
                    if (!tok.isBlank() && !tok.startsWith("[") && !"<empty>".equals(tok) && !"*".equals(tok)) {
                        optionScreenGroup.putIfAbsent(tok, group);
                    }
                }
            } else if (key.startsWith("alphaTest.")) {
                rawAlphaTest.put(key.substring("alphaTest.".length()).trim(), val);
            }
        }

        // Pass 2: discover GLSL options across all shader files
        Map<String, OptionDraft> discovered = new LinkedHashMap<>();
        Set<String> allShaderPaths = new LinkedHashSet<>();
        for (String path : archive.listFilesUnder("shaders")) {
            if (isShaderSource(path)) {
                allShaderPaths.add(path);
            }
        }
        for (String path : allShaderPaths) {
            String text = archive.readString(path).orElse("");
            String[] lines = text.split("\\R");
            for (int i = 0; i < lines.length; ++i) {
                String ln = lines[i];
                Matcher m = DEFINE_OPTION_PATTERN.matcher(ln);
                if (m.matches()) {
                    String name = m.group(1);
                    String def = m.group(2).trim();
                    List<String> allowed = parseAllowedValues(m.group(3), def);
                    discovered.putIfAbsent(name, new OptionDraft(name, def, allowed, OptionKind.VALUE));
                    continue;
                }
                Matcher cm = CONST_OPTION_PATTERN.matcher(ln);
                if (cm.matches()) {
                    String name = cm.group(1);
                    String def = cm.group(2).trim();
                    List<String> allowed = parseAllowedValues(cm.group(3), def);
                    discovered.putIfAbsent(name, new OptionDraft(name, def, allowed, OptionKind.CONST));
                    continue;
                }
                if (ln.contains("//#define ") || (ln.trim().startsWith("#define ") && i > 0 && lines[i - 1].contains("["))) {
                    Matcher tm = DEFINE_TOGGLE_PATTERN.matcher(ln);
                    if (tm.matches()) {
                        boolean commentedOut = tm.group(1) != null;
                        String name = tm.group(2);
                        String def = commentedOut ? "0" : "1";
                        discovered.putIfAbsent(name, new OptionDraft(name, def, List.of("0", "1"), OptionKind.TOGGLE));
                    }
                } else if (ln.trim().startsWith("//#define ")) {
                    Matcher tm = DEFINE_TOGGLE_PATTERN.matcher(ln);
                    if (tm.matches()) {
                        String name = tm.group(2);
                        discovered.putIfAbsent(name, new OptionDraft(name, "0", List.of("0", "1"), OptionKind.TOGGLE));
                    }
                }
            }
        }

        // Also infer VALUE/TOGGLE kind for profile/slider keys inside conditionals
        Set<String> referencedToggleTokens = new HashSet<>();
        Set<String> referencedValueTokens = new HashSet<>();
        for (Map<String, String> profMap : rawProfiles.values()) {
            for (var e : profMap.entrySet()) {
                String k = e.getKey();
                String v = e.getValue();
                if ("0".equals(v) || "1".equals(v)) {
                    referencedToggleTokens.add(k);
                } else {
                    referencedValueTokens.add(k);
                }
                discovered.putIfAbsent(k, new OptionDraft(
                        k, v, List.of("0", "1", v).stream().distinct().toList(),
                        ("0".equals(v) || "1".equals(v)) ? OptionKind.TOGGLE : OptionKind.VALUE));
            }
        }
        for (String slider : sliders) {
            discovered.putIfAbsent(slider, new OptionDraft(slider, "1", List.of("0", "1"), OptionKind.VALUE));
        }

        List<ShaderPackOption> finalOptions = new ArrayList<>(discovered.size());
        Map<String, String> effectiveDefines = new LinkedHashMap<>();
        Map<String, OptionKind> optionKinds = new LinkedHashMap<>();
        for (OptionDraft draft : discovered.values()) {
            String cur = safeOverrides.getOrDefault(draft.name, draft.defaultValue);
            String group = optionScreenGroup.getOrDefault(draft.name, "MAIN");
            boolean isSlider = sliders.contains(draft.name) || draft.allowedValues.size() > 2;
            finalOptions.add(new ShaderPackOption(
                    draft.name, cur, draft.defaultValue, draft.allowedValues, isSlider, group
            ));
            effectiveDefines.put(draft.name, cur);
            optionKinds.put(draft.name, draft.kind);
        }
        for (var e : safeOverrides.entrySet()) {
            effectiveDefines.put(e.getKey(), e.getValue());
            optionKinds.putIfAbsent(e.getKey(),
                    referencedValueTokens.contains(e.getKey()) ? OptionKind.VALUE
                            : (referencedToggleTokens.contains(e.getKey()) ? OptionKind.TOGGLE : OptionKind.VALUE));
        }

        List<ShaderPackProfile> finalProfiles = new ArrayList<>(rawProfiles.size());
        for (var e : rawProfiles.entrySet()) {
            finalProfiles.add(new ShaderPackProfile(e.getKey(), e.getValue()));
        }

        // Pass 3: evaluate conditionals inside shaders.properties using resolved active macros!
        String evaluatedProps = IrisGlslPreprocessorEvaluator.preprocessProperties(
                unfoldToNewlines(rawUnfolded), effectiveDefines, optionKinds
        );
        Map<String, String> baseMacros = IrisGlslPreprocessorEvaluator.buildBaseMacros(effectiveDefines, optionKinds, null);

        Map<String, Boolean> programEnabled = new LinkedHashMap<>();
        Map<String, Float> programScale = new LinkedHashMap<>();
        Map<Integer, BufferSizeSpec> colortexSizes = new LinkedHashMap<>();
        Map<String, Map<Integer, Boolean>> bufferFlips = new LinkedHashMap<>();
        Map<String, Integer> programBlendModes = new LinkedHashMap<>();
        Map<String, Set<Integer>> disabledColorBlendTargets = new LinkedHashMap<>();
        Map<String, Float> alphaTestThresholds = new LinkedHashMap<>();
        String noiseTexturePath = null;
        Map<String, String> customTextures = new LinkedHashMap<>();
        Map<String, String> stageTextureBindings = new LinkedHashMap<>();
        boolean cloudsOff = false;
        boolean oldLighting = true;
        boolean separateAo = true;
        boolean shadowEntities = true;
        boolean shadowBlockEntities = true;
        boolean shadowPlayer = true;
        boolean shadowCullingReversed = false;
        boolean supportsColorCorrection = true;
        List<CustomUniformDecl> customExpressions = new ArrayList<>();

        for (String line : evaluatedProps.split("\\R")) {
            String trimmed = line.trim();
            if (trimmed.isEmpty() || trimmed.startsWith("#") || trimmed.startsWith("//")) continue;
            Matcher cm = PROPS_CUSTOM_DECL.matcher(trimmed);
            if (cm.matches()) {
                boolean isUni = "uniform".equals(cm.group(1));
                customExpressions.add(new CustomUniformDecl(isUni, cm.group(2), cm.group(3), cm.group(4).trim()));
                continue;
            }
            int eq = trimmed.indexOf('=');
            if (eq <= 0) continue;
            String key = trimmed.substring(0, eq).trim();
            String val = trimmed.substring(eq + 1).trim();

            if (key.startsWith("program.") && key.endsWith(".enabled")) {
                String progKey = key.substring("program.".length(), key.length() - ".enabled".length()).trim();
                // Normalize typos like world0/deferred..enabled
                progKey = progKey.replace("..", ".");
                boolean enabled = evalPropertyBool(val, baseMacros);
                programEnabled.put(progKey, enabled);
                if (progKey.startsWith("world0/")) {
                    programEnabled.put(progKey.substring("world0/".length()), enabled);
                }
            } else if (key.startsWith("scale.")) {
                String progKey = key.substring("scale.".length()).trim();
                try {
                    float sc = Float.parseFloat(val);
                    if (sc > 0.05f && sc <= 2.0f) {
                        programScale.put(progKey, sc);
                    }
                } catch (NumberFormatException ignored) {}
            } else if (key.startsWith("size.buffer.colortex")) {
                try {
                    int rtIdx = Integer.parseInt(key.substring("size.buffer.colortex".length()).trim());
                    BufferSizeSpec spec = parseBufferSizeSpec(val, baseMacros);
                    if (spec != null) colortexSizes.put(rtIdx, spec);
                } catch (NumberFormatException ignored) {}
            } else if (key.startsWith("flip.")) {
                String rest = key.substring("flip.".length()).trim();
                int dot = rest.lastIndexOf(".colortex");
                if (dot > 0) {
                    String prog = rest.substring(0, dot).trim();
                    try {
                        int ct = Integer.parseInt(rest.substring(dot + ".colortex".length()).trim());
                        bufferFlips.computeIfAbsent(prog, _ -> new LinkedHashMap<>())
                                .put(ct, !"false".equalsIgnoreCase(val));
                    } catch (NumberFormatException ignored) {}
                }
            } else if (key.startsWith("blend.")) {
                String rest = key.substring("blend.".length()).trim();
                int colIdx = rest.indexOf(".colortex");
                if (colIdx > 0 && "off".equalsIgnoreCase(val)) {
                    String prog = rest.substring(0, colIdx).trim();
                    try {
                        int rt = Integer.parseInt(rest.substring(colIdx + ".colortex".length()).trim());
                        disabledColorBlendTargets.computeIfAbsent(prog, _ -> new LinkedHashSet<>()).add(rt);
                    } catch (NumberFormatException ignored) {}
                } else {
                    programBlendModes.put(rest, parseBlendMode(val));
                }
            } else if (key.startsWith("alphaTest.")) {
                String prog = key.substring("alphaTest.".length()).trim();
                alphaTestThresholds.put(prog, parseAlphaTestThreshold(val));
            } else if ("texture.noise".equals(key)) {
                noiseTexturePath = normalizeShaderAssetPath(val);
            } else if (key.startsWith("customTexture.")) {
                String texName = key.substring("customTexture.".length()).trim();
                if (!val.startsWith("minecraft:")) {
                    customTextures.put(texName, normalizeShaderAssetPath(val));
                }
            } else if (key.startsWith("texture.")) {
                String rest = key.substring("texture.".length()).trim();
                stageTextureBindings.put(rest, normalizeShaderAssetPath(val));
            } else if ("clouds".equals(key)) {
                cloudsOff = "off".equalsIgnoreCase(val);
            } else if ("oldLighting".equals(key)) {
                oldLighting = "true".equalsIgnoreCase(val);
            } else if ("separateAo".equals(key)) {
                separateAo = "true".equalsIgnoreCase(val);
            } else if ("shadowEntities".equals(key)) {
                shadowEntities = "true".equalsIgnoreCase(val);
            } else if ("shadowBlockEntities".equals(key)) {
                shadowBlockEntities = "true".equalsIgnoreCase(val);
            } else if ("shadowPlayer".equals(key)) {
                shadowPlayer = "true".equalsIgnoreCase(val);
            } else if ("shadow.culling".equals(key)) {
                shadowCullingReversed = "reversed".equalsIgnoreCase(val);
            } else if ("supportsColorCorrection".equals(key)) {
                supportsColorCorrection = "true".equalsIgnoreCase(val);
            }
        }

        // Fallback fill raw alphaTest if none evaluated cleanly
        for (var e : rawAlphaTest.entrySet()) {
            alphaTestThresholds.putIfAbsent(e.getKey(), parseAlphaTestThreshold(e.getValue()));
        }

        Map<String, Integer> blockIdMap = parseBlockProperties(archive);

        IrisPackConfig config = new IrisPackConfig(
                Collections.unmodifiableMap(programEnabled),
                Collections.unmodifiableMap(programScale),
                Collections.unmodifiableMap(colortexSizes),
                Collections.unmodifiableMap(bufferFlips),
                Collections.unmodifiableMap(programBlendModes),
                Collections.unmodifiableMap(disabledColorBlendTargets),
                Collections.unmodifiableMap(alphaTestThresholds),
                noiseTexturePath,
                Collections.unmodifiableMap(customTextures),
                Collections.unmodifiableMap(stageTextureBindings),
                cloudsOff,
                oldLighting,
                separateAo,
                shadowEntities,
                shadowBlockEntities,
                shadowPlayer,
                shadowCullingReversed,
                supportsColorCorrection,
                Collections.unmodifiableList(customExpressions),
                Collections.unmodifiableMap(blockIdMap)
        );

        return new ParsedMetadata(
                Collections.unmodifiableList(finalOptions),
                Collections.unmodifiableList(finalProfiles),
                Collections.unmodifiableSet(sliders),
                Collections.unmodifiableMap(rawAlphaTest),
                Collections.unmodifiableMap(effectiveDefines),
                Collections.unmodifiableMap(optionKinds),
                config
        );
    }

    private static Map<String, Integer> parseBlockProperties(ShaderPackArchive archive) {
        String raw = archive.readString("shaders/block.properties").orElse("");
        if (raw.isEmpty()) {
            return Map.of();
        }
        Map<String, Integer> map = new LinkedHashMap<>();
        for (String line : unfoldPropertyLines(raw)) {
            String trimmed = line.trim();
            if (trimmed.isEmpty() || trimmed.startsWith("#") || trimmed.startsWith("//")) continue;
            if (!trimmed.startsWith("block.")) continue;
            int eq = trimmed.indexOf('=');
            if (eq <= 6) continue;
            int id;
            try {
                id = Integer.parseInt(trimmed.substring(6, eq).trim());
            } catch (NumberFormatException e) {
                continue;
            }
            String rhs = trimmed.substring(eq + 1).trim();
            for (String tok : rhs.split("\\s+")) {
                if (tok.isEmpty()) continue;
                String clean = tok;
                if (clean.startsWith("minecraft:")) {
                    clean = clean.substring("minecraft:".length());
                } else if (clean.contains(":") && !clean.contains("=")) {
                    // Modded block prefix (e.g. byg:grass) — keep full ID
                }
                int colonState = clean.indexOf(':');
                if (colonState > 0 && clean.indexOf('=', colonState) > 0) {
                    // Preserve full state key AND add base block fallback if absent
                    map.putIfAbsent(clean, id);
                    clean = clean.substring(0, colonState);
                }
                map.putIfAbsent(clean, id);
            }
        }
        return map;
    }

    private static void parseProfileTokens(String val, Map<String, String> out) {
        for (String tok : val.split("\\s+")) {
            if (tok.isEmpty() || tok.startsWith("profile.")) continue;
            int innerEq = tok.indexOf('=');
            if (innerEq > 0) {
                out.put(tok.substring(0, innerEq).trim(), tok.substring(innerEq + 1).trim());
            } else if (tok.startsWith("!") && tok.length() > 1) {
                out.put(tok.substring(1), "0");
            } else {
                out.put(tok, "1");
            }
        }
    }

    private static boolean evalPropertyBool(String val, Map<String, String> macros) {
        String t = val.trim();
        if ("true".equalsIgnoreCase(t) || "1".equals(t) || "on".equalsIgnoreCase(t)) return true;
        if ("false".equalsIgnoreCase(t) || "0".equals(t) || "off".equalsIgnoreCase(t)) return false;
        return IrisGlslPreprocessorEvaluator.evalCondition(t, macros);
    }

    private static BufferSizeSpec parseBufferSizeSpec(String val, Map<String, String> macros) {
        String[] parts = val.trim().split("\\s+");
        if (parts.length < 2) return null;
        try {
            String sw = IrisGlslPreprocessorEvaluator.expandObjectMacros(parts[0], macros).replaceAll("[()]", "").trim();
            String sh = IrisGlslPreprocessorEvaluator.expandObjectMacros(parts[1], macros).replaceAll("[()]", "").trim();
            float w = Float.parseFloat(sw);
            float h = Float.parseFloat(sh);
            boolean isFixed = (w > 2.0f && h > 2.0f && Math.abs(w - Math.rint(w)) < 1e-3f && Math.abs(h - Math.rint(h)) < 1e-3f);
            return new BufferSizeSpec(isFixed, w, h);
        } catch (NumberFormatException e) {
            return null;
        }
    }

    private static int parseBlendMode(String val) {
        String u = val.trim().toUpperCase(Locale.ROOT);
        if ("OFF".equals(u)) return MetalityFFM.BLEND_OPAQUE;
        String[] parts = u.split("\\s+");
        if (parts.length == 2 || parts.length == 4) {
            int sRgb = mapBlendFactor(parts[0]);
            int dRgb = mapBlendFactor(parts[1]);
            int sA = parts.length == 4 ? mapBlendFactor(parts[2]) : sRgb;
            int dA = parts.length == 4 ? mapBlendFactor(parts[3]) : dRgb;
            if (sRgb >= 0 && dRgb >= 0 && sA >= 0 && dA >= 0) {
                return 0x40000000 | (sRgb & 0xF) | ((dRgb & 0xF) << 4) | ((sA & 0xF) << 8) | ((dA & 0xF) << 12);
            }
        }
        if (u.contains("ONE ONE") && !u.contains("ONE_MINUS")) return MetalityFFM.BLEND_ADDITIVE;
        if (u.contains("SRC_ALPHA") && u.contains("ONE_MINUS_SRC_ALPHA")) {
            return u.startsWith("ONE ") ? MetalityFFM.BLEND_PREMULTIPLIED : MetalityFFM.BLEND_ALPHA;
        }
        return MetalityFFM.BLEND_ALPHA;
    }

    private static int mapBlendFactor(String tok) {
        return switch (tok) {
            case "ZERO", "GL_ZERO" -> 0;
            case "ONE", "GL_ONE" -> 1;
            case "SRC_COLOR", "GL_SRC_COLOR" -> 2;
            case "ONE_MINUS_SRC_COLOR", "GL_ONE_MINUS_SRC_COLOR" -> 3;
            case "DST_COLOR", "GL_DST_COLOR" -> 4;
            case "ONE_MINUS_DST_COLOR", "GL_ONE_MINUS_DST_COLOR" -> 5;
            case "SRC_ALPHA", "GL_SRC_ALPHA" -> 6;
            case "ONE_MINUS_SRC_ALPHA", "GL_ONE_MINUS_SRC_ALPHA" -> 7;
            case "DST_ALPHA", "GL_DST_ALPHA" -> 8;
            case "ONE_MINUS_DST_ALPHA", "GL_ONE_MINUS_DST_ALPHA" -> 9;
            case "SRC_ALPHA_SATURATE", "GL_SRC_ALPHA_SATURATE" -> 14;
            default -> -1;
        };
    }

    public static float parseAlphaTestThreshold(String rule) {
        if (rule == null || rule.isBlank()) return -1.0f;
        String u = rule.trim().toUpperCase();
        if ("OFF".equals(u) || "ALWAYS".equals(u)) return -1.0f;
        String[] parts = u.split("\\s+");
        if (parts.length >= 2) {
            try {
                return Float.parseFloat(parts[1]);
            } catch (NumberFormatException ignored) {}
        }
        return 0.1f;
    }

    private static String normalizeShaderAssetPath(String raw) {
        String p = raw.trim().replace('\\', '/');
        while (p.startsWith("/")) p = p.substring(1);
        return p.startsWith("shaders/") ? p : ("shaders/" + p);
    }

    private static String unfoldToNewlines(List<String> lines) {
        return String.join("\n", lines);
    }

    private static List<String> unfoldPropertyLines(String text) {
        List<String> result = new ArrayList<>();
        StringBuilder acc = new StringBuilder();
        for (String raw : text.split("\\R")) {
            String trimmedEnd = raw.stripTrailing();
            if (trimmedEnd.endsWith("\\")) {
                acc.append(trimmedEnd, 0, strippedLength(trimmedEnd)).append(' ');
            } else {
                acc.append(raw);
                result.add(acc.toString());
                acc.setLength(0);
            }
        }
        if (!acc.isEmpty()) {
            result.add(acc.toString());
        }
        return result;
    }

    private static int strippedLength(String s) {
        return Math.max(0, s.length() - 1);
    }

    private static List<String> parseAllowedValues(String rawList, String def) {
        List<String> vals = new ArrayList<>();
        for (String s : rawList.trim().split("\\s+")) {
            if (!s.isBlank()) vals.add(s.trim());
        }
        if (vals.isEmpty()) {
            vals.add(def);
        } else if (!vals.contains(def)) {
            vals.add(0, def);
        }
        return vals.stream().distinct().toList();
    }

    private static boolean isShaderSource(String path) {
        String lower = path.toLowerCase();
        return lower.endsWith(".glsl")
                || lower.endsWith(".vsh")
                || lower.endsWith(".fsh")
                || lower.endsWith(".csh")
                || lower.endsWith(".gsh");
    }

    private record OptionDraft(String name, String defaultValue, List<String> allowedValues, OptionKind kind) {}
}
