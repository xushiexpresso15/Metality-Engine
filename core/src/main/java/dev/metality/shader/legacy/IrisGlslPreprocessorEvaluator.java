package dev.metality.shader.legacy;

import dev.metality.shader.legacy.IrisPropertiesAndOptionParser.OptionKind;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Deque;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Full C-preprocessor & active-directive extractor for Legacy Iris / OptiFine GLSL shaders and
 * {@code shaders.properties}.
 * <ul>
 *   <li>Respects TOGGLE vs VALUE options: disabled toggles remain undefined so {@code #ifdef OPT} is false.</li>
 *   <li>Expands {@code #include} strictly inside active conditional branches (resolving relative and {@code "/..."} paths).</li>
 *   <li>Extracts active Iris comment/const directives ({@code RENDERTARGETS}, {@code DRAWBUFFERS},
 *       {@code colortexNFormat}, {@code colortexNClear}, {@code colortexNClearColor}, {@code colortexNMipmapEnabled},
 *       {@code shadowMapResolution}, {@code shadowDistance}, {@code shadowMapBias}, {@code sunPathRotation},
 *       {@code noiseTextureResolution}, {@code shadowHardwareFiltering}, etc.).</li>
 * </ul>
 */
public final class IrisGlslPreprocessorEvaluator {

    private static final int MAX_INCLUDE_DEPTH = 32;
    private static final Pattern INCLUDE_PATTERN = Pattern.compile("^\\s*#include\\s+\"([^\"]+)\"\\s*(?://.*)?$");
    private static final Pattern DEFINE_PATTERN = Pattern.compile("^\\s*#define\\s+([A-Za-z_][A-Za-z0-9_]*)(?:\\s+(.*))?$");
    private static final Pattern UNDEF_PATTERN = Pattern.compile("^\\s*#undef\\s+([A-Za-z_][A-Za-z0-9_]*)\\s*(?://.*)?$");
    private static final Pattern IFDEF_PATTERN = Pattern.compile("^\\s*#(ifdef|ifndef)\\s+([A-Za-z_][A-Za-z0-9_]*)\\b.*$");

    private static final Pattern RENDERTARGETS_PATTERN = Pattern.compile("/\\*\\s*RENDERTARGETS\\s*:\\s*([0-9,\\s]+)\\*/");
    private static final Pattern DRAWBUFFERS_PATTERN = Pattern.compile("/\\*\\s*DRAWBUFFERS\\s*:\\s*([0-9]+)\\s*\\*/");

    private static final Pattern CONST_COLORTEX_FORMAT = Pattern.compile(
            "\\bconst\\s+int\\s+(colortex([0-9]+)|shadowcolor([0-9]+))Format\\s*=\\s*([A-Za-z0-9_]+)\\s*;"
    );
    private static final Pattern CONST_COLORTEX_CLEAR = Pattern.compile(
            "\\bconst\\s+bool\\s+colortex([0-9]+)Clear\\s*=\\s*(true|false)\\s*;"
    );
    private static final Pattern CONST_COLORTEX_MIPMAP = Pattern.compile(
            "\\bconst\\s+bool\\s+colortex([0-9]+)MipmapEnabled\\s*=\\s*(true|false)\\s*;"
    );
    private static final Pattern CONST_COLORTEX_CLEAR_COLOR = Pattern.compile(
            "\\bconst\\s+vec4\\s+colortex([0-9]+)ClearColor\\s*=\\s*vec4\\s*\\(([^)]+)\\)\\s*;"
    );
    private static final Pattern CONST_SHADOW_RES = Pattern.compile(
            "\\bconst\\s+int\\s+shadowMapResolution\\s*=\\s*([0-9]+)\\s*;"
    );
    private static final Pattern CONST_SHADOW_DIST = Pattern.compile(
            "\\bconst\\s+float\\s+shadowDistance\\s*=\\s*([0-9]+(?:\\.[0-9]*)?)\\s*;"
    );
    private static final Pattern CONST_SHADOW_BIAS = Pattern.compile(
            "\\bconst\\s+float\\s+shadowMapBias\\s*=\\s*([^;]+);"
    );
    private static final Pattern CONST_SUN_ROT = Pattern.compile(
            "\\bconst\\s+float\\s+sunPathRotation\\s*=\\s*([+-]?[0-9]+(?:\\.[0-9]*)?)\\s*;"
    );
    private static final Pattern CONST_NOISE_RES = Pattern.compile(
            "\\bconst\\s+int\\s+noiseTextureResolution\\s*=\\s*([0-9]+)\\s*;"
    );
    private static final Pattern CONST_SHADOW_HW_FILTER = Pattern.compile(
            "\\bconst\\s+bool\\s+shadowHardwareFiltering([0-9]*)\\s*=\\s*(true|false)\\s*;"
    );
    private static final Pattern CONST_FLOAT_SETTING = Pattern.compile(
            "\\bconst\\s+float\\s+(ambientOcclusionLevel|drynessHalflife|wetnessHalflife|eyeBrightnessHalflife|centerDepthHalflife|shadowDistanceRenderMul)\\s*=\\s*([+-]?[0-9]+(?:\\.[0-9]*)?)\\s*;"
    );

    public record ExtractedDirectives(
            int[] renderTargets,
            Map<Integer, String> colortexFormats,
            Map<Integer, String> shadowColorFormats,
            Map<Integer, Boolean> colortexClear,
            Map<Integer, float[]> colortexClearColors,
            Map<Integer, Boolean> colortexMipmaps,
            Integer shadowMapResolution,
            Float shadowDistance,
            Float shadowMapBias,
            Float sunPathRotation,
            Integer noiseTextureResolution,
            Boolean shadowHardwareFiltering,
            Float ambientOcclusionLevel,
            Float drynessHalflife,
            Float wetnessHalflife,
            Float eyeBrightnessHalflife
    ) {}

    public record PreprocessedShader(
            String activeGlsl,
            ExtractedDirectives directives,
            Map<String, String> finalMacros
    ) {}

    private static final class CondFrame {
        final boolean parentActive;
        boolean currentActive;
        boolean branchTaken;

        CondFrame(boolean parentActive, boolean cond) {
            this.parentActive = parentActive;
            this.currentActive = parentActive && cond;
            this.branchTaken = cond;
        }
    }

    private IrisGlslPreprocessorEvaluator() {}

    public static Map<String, String> buildBaseMacros(
            Map<String, String> activeDefines,
            Map<String, OptionKind> optionKinds,
            String programDefine
    ) {
        Map<String, String> macros = new LinkedHashMap<>();
        // Platform / Iris feature defines
        macros.put("MC_VERSION", "12104");
        macros.put("MC_GL_VERSION", "410");
        macros.put("MC_GLSL_VERSION", "410");
        macros.put("MC_OS_MAC", "1");
        macros.put("MC_VENDOR_APPLE", "1");
        macros.put("MC_RENDER_QUALITY", "1.0");
        macros.put("MC_SHADOW_QUALITY", "1.0");
        macros.put("MC_HAND_DEPTH", "0.125");
        macros.put("IS_IRIS", "1");
        macros.put("IRIS_VERSION", "10808");
        macros.put("IRIS_FEATURE_SEPARATE_HARDWARE_SAMPLERS", "1");
        macros.put("IRIS_FEATURE_ENTITY_TRANSLUCENT", "1");
        macros.put("MC_NORMAL_MAP", "1");
        macros.put("MC_SPECULAR_MAP", "1");
        macros.put("METALITY_APPLE_SILICON", "1");
        macros.put("MC_RENDER_STAGE_NONE", "0");
        macros.put("MC_RENDER_STAGE_SKY", "1");
        macros.put("MC_RENDER_STAGE_SUNSET", "2");
        macros.put("MC_RENDER_STAGE_CUSTOM_SKY", "3");
        macros.put("MC_RENDER_STAGE_SUN", "4");
        macros.put("MC_RENDER_STAGE_MOON", "5");
        macros.put("MC_RENDER_STAGE_STARS", "6");
        macros.put("MC_RENDER_STAGE_VOID", "7");
        macros.put("MC_RENDER_STAGE_TERRAIN_SOLID", "8");
        macros.put("MC_RENDER_STAGE_TERRAIN_CUTOUT_MIPPED", "9");
        macros.put("MC_RENDER_STAGE_TERRAIN_CUTOUT", "10");
        macros.put("MC_RENDER_STAGE_ENTITIES", "11");
        macros.put("MC_RENDER_STAGE_BLOCK_ENTITIES", "12");
        macros.put("MC_RENDER_STAGE_DESTROY", "13");
        macros.put("MC_RENDER_STAGE_OUTLINE", "14");
        macros.put("MC_RENDER_STAGE_DEBUG", "15");
        macros.put("MC_RENDER_STAGE_HAND_SOLID", "16");
        macros.put("MC_RENDER_STAGE_TERRAIN_TRANSLUCENT", "17");
        macros.put("MC_RENDER_STAGE_TRIPWIRE", "18");
        macros.put("MC_RENDER_STAGE_PARTICLES", "19");
        macros.put("MC_RENDER_STAGE_CLOUDS", "20");
        macros.put("MC_RENDER_STAGE_RAIN_SNOW", "21");
        macros.put("MC_RENDER_STAGE_WORLD_BORDER", "22");
        macros.put("MC_RENDER_STAGE_HAND_TRANSLUCENT", "23");

        if (programDefine != null && !programDefine.isBlank()) {
            macros.put(programDefine, "1");
        }

        if (activeDefines != null) {
            for (var e : activeDefines.entrySet()) {
                String name = e.getKey();
                String val = e.getValue() != null ? e.getValue().trim() : "";
                OptionKind kind = optionKinds != null ? optionKinds.get(name) : null;
                if (kind == OptionKind.TOGGLE) {
                    if (isTruthyToggleValue(val)) {
                        macros.put(name, "1");
                    } else {
                        macros.remove(name);
                    }
                } else {
                    if ("false".equalsIgnoreCase(val)) {
                        macros.put(name, "0");
                    } else if ("true".equalsIgnoreCase(val)) {
                        macros.put(name, "1");
                    } else if (!val.isEmpty()) {
                        macros.put(name, val);
                    }
                }
            }
        }
        return macros;
    }

    public static boolean isTruthyToggleValue(String val) {
        if (val == null) return false;
        String t = val.trim();
        return !t.isEmpty() && !"0".equals(t) && !"false".equalsIgnoreCase(t) && !"off".equalsIgnoreCase(t);
    }

    /**
     * Evaluates {@code #if/#ifdef/#ifndef/#elif/#else/#endif} blocks inside {@code shaders.properties}
     * (keeping all property lines whose active condition stack evaluates to true).
     */
    public static String preprocessProperties(
            String rawProperties,
            Map<String, String> activeDefines,
            Map<String, OptionKind> optionKinds
    ) {
        Map<String, String> macros = buildBaseMacros(activeDefines, optionKinds, null);
        Deque<CondFrame> stack = new ArrayDeque<>();
        StringBuilder out = new StringBuilder(rawProperties.length());
        for (String line : rawProperties.split("\\R", -1)) {
            String t = line.trim();
            if (handleConditionalDirective(t, stack, macros)) {
                continue;
            }
            if (!isStackActive(stack)) {
                continue;
            }
            if (t.startsWith("#define ")) {
                Matcher dm = DEFINE_PATTERN.matcher(t);
                if (dm.matches()) {
                    String sym = dm.group(1);
                    String body = dm.group(2) != null ? stripInlineComment(dm.group(2)).trim() : "1";
                    macros.put(sym, body.isEmpty() ? "1" : body);
                }
                continue;
            }
            out.append(line).append('\n');
        }
        return out.toString();
    }

    /**
     * Preprocesses an Iris shader entry file: evaluates preprocessor conditionals while lazily expanding
     * {@code #include} directives inside active branches, enforces option overrides, and extracts Iris
     * directives (including comment-embedded {@code colortexNFormat} / {@code DRAWBUFFERS} / {@code RENDERTARGETS}).
     */
    public static PreprocessedShader preprocessShader(
            ShaderPackArchive archive,
            String entryFilePath,
            Map<String, String> activeDefines,
            Map<String, OptionKind> optionKinds,
            String programDefine
    ) {
        String raw = archive.readString(entryFilePath).orElse("");
        return preprocessShaderSource(archive, entryFilePath, raw, activeDefines, optionKinds, programDefine);
    }

    public static PreprocessedShader preprocessShaderSource(
            ShaderPackArchive archive,
            String virtualPath,
            String rawSource,
            Map<String, String> activeDefines,
            Map<String, OptionKind> optionKinds,
            String programDefine
    ) {
        Map<String, String> macros = buildBaseMacros(activeDefines, optionKinds, programDefine);
        Map<String, OptionKind> safeKinds = optionKinds != null ? optionKinds : Map.of();
        Set<String> overriddenKeys = activeDefines != null ? activeDefines.keySet() : Set.of();

        StringBuilder activeWithComments = new StringBuilder(16384);
        StringBuilder activeStripped = new StringBuilder(16384);
        Deque<CondFrame> stack = new ArrayDeque<>();
        Set<String> includeStack = new HashSet<>();
        includeStack.add(virtualPath);

        processRawSource(
                archive, virtualPath, rawSource, 0, includeStack, stack, macros, safeKinds, overriddenKeys,
                activeWithComments, activeStripped
        );

        String withComments = activeWithComments.toString();
        ExtractedDirectives dirs = extractDirectives(withComments);
        return new PreprocessedShader(activeStripped.toString(), dirs, Collections.unmodifiableMap(macros));
    }

    private static void processFile(
            ShaderPackArchive archive,
            String filePath,
            int depth,
            Set<String> includeStack,
            Deque<CondFrame> stack,
            Map<String, String> macros,
            Map<String, OptionKind> optionKinds,
            Set<String> overriddenKeys,
            StringBuilder outWithComments,
            StringBuilder outCode
    ) {
        if (depth > MAX_INCLUDE_DEPTH) {
            return;
        }
        String raw = archive.readString(filePath).orElse("");
        processRawSource(archive, filePath, raw, depth, includeStack, stack, macros, optionKinds, overriddenKeys, outWithComments, outCode);
    }

    private static void processRawSource(
            ShaderPackArchive archive,
            String filePath,
            String raw,
            int depth,
            Set<String> includeStack,
            Deque<CondFrame> stack,
            Map<String, String> macros,
            Map<String, OptionKind> optionKinds,
            Set<String> overriddenKeys,
            StringBuilder outWithComments,
            StringBuilder outCode
    ) {
        if (depth > MAX_INCLUDE_DEPTH || raw == null || raw.isEmpty()) {
            return;
        }
        String joined = joinBackslashContinuations(raw);
        String[] lines = joined.split("\\R", -1);
        String dir = parentDir(filePath);
        boolean inBlockComment = false;

        for (String line : lines) {
            // Preserve raw line for comment-embedded directive extraction when branch is active
            boolean branchActive = isStackActive(stack);
            if (branchActive) {
                outWithComments.append(line).append('\n');
            }

            // Strip comments carefully to detect preprocessor lines reliably
            StringBuilder codePart = new StringBuilder(line.length());
            int n = line.length();
            for (int i = 0; i < n; ) {
                if (inBlockComment) {
                    int end = line.indexOf("*/", i);
                    if (end < 0) {
                        i = n;
                        break;
                    }
                    inBlockComment = false;
                    codePart.append(' ');
                    i = end + 2;
                } else {
                    char c = line.charAt(i);
                    if (c == '/' && i + 1 < n && line.charAt(i + 1) == '/') {
                        break;
                    }
                    if (c == '/' && i + 1 < n && line.charAt(i + 1) == '*') {
                        inBlockComment = true;
                        i += 2;
                    } else {
                        codePart.append(c);
                        ++i;
                    }
                }
            }

            String cleaned = codePart.toString();
            String trimmed = cleaned.trim();

            if (handleConditionalDirective(trimmed, stack, macros)) {
                continue;
            }
            if (!isStackActive(stack)) {
                continue;
            }

            if (trimmed.startsWith("#version") || trimmed.startsWith("#extension")) {
                // Handled centrally by LegacyGlslPreprocessor header
                continue;
            }

            Matcher incM = INCLUDE_PATTERN.matcher(trimmed);
            if (incM.matches()) {
                String inc = incM.group(1).trim().replace('\\', '/');
                String targetPath = inc.startsWith("/") ? ("shaders" + inc) : normalizeJoin(dir, inc);
                if (!includeStack.contains(targetPath) && archive.exists(targetPath)) {
                    includeStack.add(targetPath);
                    processFile(
                            archive, targetPath, depth + 1, includeStack, stack,
                            macros, optionKinds, overriddenKeys, outWithComments, outCode
                    );
                    includeStack.remove(targetPath);
                } else if (!archive.exists(targetPath)) {
                    outCode.append("// missing include: ").append(targetPath).append('\n');
                }
                continue;
            }

            if (trimmed.startsWith("#define ")) {
                Matcher dm = DEFINE_PATTERN.matcher(trimmed);
                if (dm.matches()) {
                    String sym = dm.group(1);
                    String rhs = dm.group(2) != null ? dm.group(2).trim() : "";
                    // Check if overridden by option config or toggle option
                    if (overriddenKeys.contains(sym)) {
                        OptionKind kind = optionKinds.get(sym);
                        if (kind == OptionKind.TOGGLE && !macros.containsKey(sym)) {
                            // Disabled toggle must NOT define anything!
                            outCode.append("// option disabled (toggle): ").append(sym).append('\n');
                            continue;
                        }
                        if (macros.containsKey(sym) && !sym.contains("(")) {
                            String ov = macros.get(sym);
                            if (rhs.isEmpty() && kind == OptionKind.TOGGLE) {
                                outCode.append("#define ").append(sym).append('\n');
                            } else {
                                outCode.append("#define ").append(sym).append(' ').append(ov).append('\n');
                            }
                            continue;
                        }
                    }
                    // Skip function-like macros from macro table replacement unless object-like
                    if (!sym.contains("(") && !cleaned.contains("#define " + sym + "(")) {
                        String valStr = rhs.isEmpty() ? "1" : expandObjectMacros(rhs, macros);
                        macros.put(sym, valStr);
                    }
                    outCode.append(cleaned).append('\n');
                    continue;
                }
            }

            if (trimmed.startsWith("#undef ")) {
                Matcher um = UNDEF_PATTERN.matcher(trimmed);
                if (um.matches()) {
                    macros.remove(um.group(1));
                }
                outCode.append(cleaned).append('\n');
                continue;
            }

            if (!trimmed.isEmpty()) {
                outCode.append(cleaned).append('\n');
            }
        }
    }

    private static boolean handleConditionalDirective(String trimmed, Deque<CondFrame> stack, Map<String, String> macros) {
        if (trimmed.startsWith("#ifdef ") || trimmed.startsWith("#ifndef ")) {
            Matcher m = IFDEF_PATTERN.matcher(trimmed);
            if (m.matches()) {
                boolean isIfDef = "ifdef".equals(m.group(1));
                boolean isDef = macros.containsKey(m.group(2));
                boolean cond = isIfDef == isDef;
                stack.push(new CondFrame(isStackActive(stack), cond));
                return true;
            }
        }
        if (trimmed.startsWith("#if ") || trimmed.startsWith("#if(")) {
            String expr = trimmed.substring(3).trim();
            boolean cond = evalCondition(expr, macros);
            stack.push(new CondFrame(isStackActive(stack), cond));
            return true;
        }
        if (trimmed.startsWith("#elif ") || trimmed.startsWith("#elif(")) {
            if (!stack.isEmpty()) {
                CondFrame top = stack.peek();
                if (top.parentActive && !top.branchTaken) {
                    String expr = trimmed.substring(5).trim();
                    boolean cond = evalCondition(expr, macros);
                    top.currentActive = cond;
                    top.branchTaken = cond;
                } else {
                    top.currentActive = false;
                }
            }
            return true;
        }
        if ("#else".equals(trimmed) || trimmed.startsWith("#else ")) {
            if (!stack.isEmpty()) {
                CondFrame top = stack.peek();
                if (top.parentActive && !top.branchTaken) {
                    top.currentActive = true;
                    top.branchTaken = true;
                } else {
                    top.currentActive = false;
                }
            }
            return true;
        }
        if ("#endif".equals(trimmed) || trimmed.startsWith("#endif ")) {
            if (!stack.isEmpty()) {
                stack.pop();
            }
            return true;
        }
        return false;
    }

    private static boolean isStackActive(Deque<CondFrame> stack) {
        return stack.isEmpty() || stack.peek().currentActive;
    }

    // ---- Recursive-descent C preprocessor #if integer/float evaluator ----
    public static boolean evalCondition(String expr, Map<String, String> macros) {
        try {
            String prepared = replaceDefinedOps(expr, macros);
            String expanded = expandObjectMacros(prepared, macros);
            double v = new PreprocExprParser(expanded).parseExpr();
            return Math.abs(v) > 1e-12 && !Double.isNaN(v);
        } catch (RuntimeException e) {
            return false;
        }
    }

    private static String replaceDefinedOps(String s, Map<String, String> macros) {
        StringBuilder sb = new StringBuilder(s.length());
        int i = 0;
        int n = s.length();
        while (i < n) {
            if (isIdentStart(s.charAt(i))) {
                int j = i + 1;
                while (j < n && isIdentPart(s.charAt(j))) ++j;
                String id = s.substring(i, j);
                if ("defined".equals(id)) {
                    int k = j;
                    while (k < n && Character.isWhitespace(s.charAt(k))) ++k;
                    boolean hasParen = (k < n && s.charAt(k) == '(');
                    if (hasParen) {
                        ++k;
                        while (k < n && Character.isWhitespace(s.charAt(k))) ++k;
                    }
                    int symStart = k;
                    while (k < n && isIdentPart(s.charAt(k))) ++k;
                    String sym = s.substring(symStart, k);
                    if (hasParen) {
                        while (k < n && Character.isWhitespace(s.charAt(k))) ++k;
                        if (k < n && s.charAt(k) == ')') ++k;
                    }
                    sb.append(macros.containsKey(sym) ? " 1 " : " 0 ");
                    i = k;
                    continue;
                }
                sb.append(id);
                i = j;
            } else {
                sb.append(s.charAt(i++));
            }
        }
        return sb.toString();
    }

    public static String expandObjectMacros(String input, Map<String, String> macros) {
        String current = input;
        for (int pass = 0; pass < 6; ++pass) {
            boolean changed = false;
            StringBuilder sb = new StringBuilder(current.length());
            int n = current.length();
            for (int i = 0; i < n; ) {
                char c = current.charAt(i);
                if (isIdentStart(c)) {
                    int j = i + 1;
                    while (j < n && isIdentPart(current.charAt(j))) ++j;
                    String id = current.substring(i, j);
                    String rep = macros.get(id);
                    if (rep != null && !id.equals(rep) && !rep.isBlank()) {
                        sb.append('(').append(rep).append(')');
                        changed = true;
                    } else {
                        sb.append(id);
                    }
                    i = j;
                } else {
                    sb.append(c);
                    ++i;
                }
            }
            current = sb.toString();
            if (!changed) break;
        }
        return current;
    }

    private static final class PreprocExprParser {
        private final String s;
        private int pos = 0;

        PreprocExprParser(String s) {
            this.s = s;
        }

        double parseExpr() { return parseTernary(); }

        private void skipWs() {
            while (pos < s.length() && Character.isWhitespace(s.charAt(pos))) ++pos;
        }

        private boolean match(String op) {
            skipWs();
            if (s.startsWith(op, pos)) {
                pos += op.length();
                return true;
            }
            return false;
        }

        private double parseTernary() {
            double c = parseOr();
            if (match("?")) {
                double t = parseExpr();
                match(":");
                double f = parseTernary();
                return Math.abs(c) > 1e-12 ? t : f;
            }
            return c;
        }

        private double parseOr() {
            double v = parseAnd();
            while (match("||")) {
                double r = parseAnd();
                v = (Math.abs(v) > 1e-12 || Math.abs(r) > 1e-12) ? 1.0 : 0.0;
            }
            return v;
        }

        private double parseAnd() {
            double v = parseBitOr();
            while (match("&&")) {
                double r = parseBitOr();
                v = (Math.abs(v) > 1e-12 && Math.abs(r) > 1e-12) ? 1.0 : 0.0;
            }
            return v;
        }

        private double parseBitOr() {
            double v = parseBitXor();
            while (true) {
                skipWs();
                if (pos < s.length() && s.charAt(pos) == '|' && (pos + 1 >= s.length() || s.charAt(pos + 1) != '|')) {
                    ++pos;
                    v = (double) (((long) v) | ((long) parseBitXor()));
                } else break;
            }
            return v;
        }

        private double parseBitXor() {
            double v = parseBitAnd();
            while (match("^")) {
                v = (double) (((long) v) ^ ((long) parseBitAnd()));
            }
            return v;
        }

        private double parseBitAnd() {
            double v = parseEq();
            while (true) {
                skipWs();
                if (pos < s.length() && s.charAt(pos) == '&' && (pos + 1 >= s.length() || s.charAt(pos + 1) != '&')) {
                    ++pos;
                    v = (double) (((long) v) & ((long) parseEq()));
                } else break;
            }
            return v;
        }

        private double parseEq() {
            double v = parseRel();
            while (true) {
                if (match("==")) v = (Math.abs(v - parseRel()) < 1e-9) ? 1.0 : 0.0;
                else if (match("!=")) v = (Math.abs(v - parseRel()) >= 1e-9) ? 1.0 : 0.0;
                else break;
            }
            return v;
        }

        private double parseRel() {
            double v = parseShift();
            while (true) {
                skipWs();
                if (s.startsWith("<<", pos) || s.startsWith(">>", pos)) break;
                if (match("<=")) v = (v <= parseShift()) ? 1.0 : 0.0;
                else if (match(">=")) v = (v >= parseShift()) ? 1.0 : 0.0;
                else if (match("<")) v = (v < parseShift()) ? 1.0 : 0.0;
                else if (match(">")) v = (v > parseShift()) ? 1.0 : 0.0;
                else break;
            }
            return v;
        }

        private double parseShift() {
            double v = parseAdd();
            while (true) {
                if (match("<<")) v = (double) (((long) v) << ((long) parseAdd()));
                else if (match(">>")) v = (double) (((long) v) >> ((long) parseAdd()));
                else break;
            }
            return v;
        }

        private double parseAdd() {
            double v = parseMul();
            while (true) {
                if (match("+")) v += parseMul();
                else if (match("-")) v -= parseMul();
                else break;
            }
            return v;
        }

        private double parseMul() {
            double v = parseUnary();
            while (true) {
                if (match("*")) v *= parseUnary();
                else if (match("/")) {
                    double d = parseUnary();
                    v = Math.abs(d) > 1e-12 ? (v / d) : 0.0;
                } else if (match("%")) {
                    double d = parseUnary();
                    v = Math.abs(d) > 1e-12 ? (v % d) : 0.0;
                } else break;
            }
            return v;
        }

        private double parseUnary() {
            if (match("!")) return (Math.abs(parseUnary()) <= 1e-12) ? 1.0 : 0.0;
            if (match("~")) return (double) (~((long) parseUnary()));
            if (match("+")) return parseUnary();
            if (match("-")) return -parseUnary();
            return parsePrimary();
        }

        private double parsePrimary() {
            skipWs();
            if (pos >= s.length()) return 0.0;
            if (s.charAt(pos) == '(') {
                ++pos;
                double v = parseExpr();
                match(")");
                return v;
            }
            int start = pos;
            char c = s.charAt(pos);
            if (Character.isDigit(c) || c == '.') {
                if (c == '0' && pos + 1 < s.length() && (s.charAt(pos + 1) == 'x' || s.charAt(pos + 1) == 'X')) {
                    pos += 2;
                    int hx = pos;
                    while (pos < s.length() && isHex(s.charAt(pos))) ++pos;
                    String hs = s.substring(hx, pos);
                    while (pos < s.length() && (s.charAt(pos) == 'u' || s.charAt(pos) == 'U' || s.charAt(pos) == 'l' || s.charAt(pos) == 'L')) ++pos;
                    return hs.isEmpty() ? 0.0 : (double) Long.parseLong(hs, 16);
                }
                while (pos < s.length() && (Character.isDigit(s.charAt(pos)) || s.charAt(pos) == '.')) ++pos;
                if (pos < s.length() && (s.charAt(pos) == 'e' || s.charAt(pos) == 'E')) {
                    ++pos;
                    if (pos < s.length() && (s.charAt(pos) == '+' || s.charAt(pos) == '-')) ++pos;
                    while (pos < s.length() && Character.isDigit(s.charAt(pos))) ++pos;
                }
                String num = s.substring(start, pos);
                while (pos < s.length() && (s.charAt(pos) == 'f' || s.charAt(pos) == 'F'
                        || s.charAt(pos) == 'u' || s.charAt(pos) == 'U'
                        || s.charAt(pos) == 'l' || s.charAt(pos) == 'L')) {
                    ++pos;
                }
                try {
                    return Double.parseDouble(num);
                } catch (NumberFormatException e) {
                    return 0.0;
                }
            }
            if (isIdentStart(c)) {
                while (pos < s.length() && isIdentPart(s.charAt(pos))) ++pos;
                String id = s.substring(start, pos);
                if ("true".equals(id)) return 1.0;
                if ("false".equals(id)) return 0.0;
                // Undefined identifier in #if evaluates to 0 per C/GLSL specification
                return 0.0;
            }
            ++pos;
            return 0.0;
        }
    }

    // ---- Directive Extraction from Active Code + Comments ----
    public static ExtractedDirectives extractDirectives(String activeWithComments) {
        int[] renderTargets = new int[]{0};
        Matcher rtm = RENDERTARGETS_PATTERN.matcher(activeWithComments);
        while (rtm.find()) {
            List<Integer> list = new ArrayList<>();
            for (String tok : rtm.group(1).split(",")) {
                String t = tok.trim();
                if (!t.isEmpty()) {
                    try { list.add(Integer.parseInt(t)); } catch (NumberFormatException ignored) {}
                }
            }
            if (!list.isEmpty()) {
                renderTargets = list.stream().mapToInt(Integer::intValue).toArray();
            }
        }
        if (!RENDERTARGETS_PATTERN.matcher(activeWithComments).find()) {
            Matcher dbm = DRAWBUFFERS_PATTERN.matcher(activeWithComments);
            while (dbm.find()) {
                String digits = dbm.group(1).trim();
                int[] arr = new int[digits.length()];
                for (int i = 0; i < digits.length(); ++i) {
                    arr[i] = Character.digit(digits.charAt(i), 10);
                }
                if (arr.length > 0) {
                    renderTargets = arr;
                }
            }
        }

        Map<Integer, String> colortexFormats = new LinkedHashMap<>();
        Map<Integer, String> shadowColorFormats = new LinkedHashMap<>();
        Matcher fm = CONST_COLORTEX_FORMAT.matcher(activeWithComments);
        while (fm.find()) {
            if (fm.group(2) != null) {
                colortexFormats.put(Integer.parseInt(fm.group(2)), fm.group(4).trim());
            } else if (fm.group(3) != null) {
                shadowColorFormats.put(Integer.parseInt(fm.group(3)), fm.group(4).trim());
            }
        }

        Map<Integer, Boolean> colortexClear = new LinkedHashMap<>();
        Matcher cm = CONST_COLORTEX_CLEAR.matcher(activeWithComments);
        while (cm.find()) {
            colortexClear.put(Integer.parseInt(cm.group(1)), "true".equals(cm.group(2)));
        }

        Map<Integer, Boolean> colortexMipmaps = new LinkedHashMap<>();
        Matcher mm = CONST_COLORTEX_MIPMAP.matcher(activeWithComments);
        while (mm.find()) {
            colortexMipmaps.put(Integer.parseInt(mm.group(1)), "true".equals(mm.group(2)));
        }

        Map<Integer, float[]> colortexClearColors = new LinkedHashMap<>();
        Matcher ccm = CONST_COLORTEX_CLEAR_COLOR.matcher(activeWithComments);
        while (ccm.find()) {
            int idx = Integer.parseInt(ccm.group(1));
            float[] rgba = parseVec4Args(ccm.group(2));
            if (rgba != null) {
                colortexClearColors.put(idx, rgba);
            }
        }

        Integer shadowRes = null;
        Matcher srm = CONST_SHADOW_RES.matcher(activeWithComments);
        while (srm.find()) {
            shadowRes = Integer.parseInt(srm.group(1));
        }

        Float shadowDist = null;
        Matcher sdm = CONST_SHADOW_DIST.matcher(activeWithComments);
        while (sdm.find()) {
            shadowDist = Float.parseFloat(sdm.group(1));
        }

        Float shadowBias = null;
        Matcher sbm = CONST_SHADOW_BIAS.matcher(activeWithComments);
        while (sbm.find()) {
            String rawBias = sbm.group(1).trim();
            rawBias = rawBias.replace("shadowDistance", Float.toString(shadowDist != null ? shadowDist : 128.0f));
            try {
                double val = new PreprocExprParser(rawBias).parseExpr();
                if (val > 0.0 && val <= 1.0) shadowBias = (float) val;
            } catch (RuntimeException ignored) {}
        }

        Float sunRot = null;
        Matcher srot = CONST_SUN_ROT.matcher(activeWithComments);
        while (srot.find()) {
            sunRot = Float.parseFloat(srot.group(1));
        }

        Integer noiseRes = null;
        Matcher nm = CONST_NOISE_RES.matcher(activeWithComments);
        while (nm.find()) {
            noiseRes = Integer.parseInt(nm.group(1));
        }

        Boolean shadowHwFilter = null;
        Matcher hwf = CONST_SHADOW_HW_FILTER.matcher(activeWithComments);
        while (hwf.find()) {
            if (hwf.group(1).isEmpty() || "0".equals(hwf.group(1))) {
                shadowHwFilter = "true".equals(hwf.group(2));
            }
        }

        Float aoLevel = null;
        Float dryness = null;
        Float wetness = null;
        Float eyeBrightHalf = null;
        Matcher flm = CONST_FLOAT_SETTING.matcher(activeWithComments);
        while (flm.find()) {
            String k = flm.group(1);
            float v = Float.parseFloat(flm.group(2));
            switch (k) {
                case "ambientOcclusionLevel" -> aoLevel = v;
                case "drynessHalflife" -> dryness = v;
                case "wetnessHalflife" -> wetness = v;
                case "eyeBrightnessHalflife" -> eyeBrightHalf = v;
                default -> {}
            }
        }

        return new ExtractedDirectives(
                renderTargets,
                colortexFormats,
                shadowColorFormats,
                colortexClear,
                colortexClearColors,
                colortexMipmaps,
                shadowRes,
                shadowDist,
                shadowBias,
                sunRot,
                noiseRes,
                shadowHwFilter,
                aoLevel,
                dryness,
                wetness,
                eyeBrightHalf
        );
    }

    private static float[] parseVec4Args(String argStr) {
        String[] parts = argStr.split(",");
        try {
            if (parts.length == 1) {
                float v = Float.parseFloat(parts[0].trim());
                return new float[]{v, v, v, v};
            }
            if (parts.length == 4) {
                return new float[]{
                        Float.parseFloat(parts[0].trim()),
                        Float.parseFloat(parts[1].trim()),
                        Float.parseFloat(parts[2].trim()),
                        Float.parseFloat(parts[3].trim())
                };
            }
        } catch (NumberFormatException ignored) {}
        return null;
    }

    private static String joinBackslashContinuations(String text) {
        String[] raw = text.split("\\R", -1);
        StringBuilder out = new StringBuilder(text.length());
        StringBuilder pending = new StringBuilder();
        for (String line : raw) {
            String stripped = line.stripTrailing();
            if (stripped.endsWith("\\")) {
                pending.append(stripped, 0, stripped.length() - 1).append(' ');
            } else {
                if (!pending.isEmpty()) {
                    out.append(pending).append(line).append('\n');
                    pending.setLength(0);
                } else {
                    out.append(line).append('\n');
                }
            }
        }
        if (!pending.isEmpty()) {
            out.append(pending).append('\n');
        }
        return out.toString();
    }

    private static String stripInlineComment(String s) {
        int idx = s.indexOf("//");
        if (idx >= 0) s = s.substring(0, idx);
        int bidx = s.indexOf("/*");
        if (bidx >= 0) s = s.substring(0, bidx);
        return s;
    }

    private static boolean isIdentStart(char c) {
        return Character.isLetter(c) || c == '_';
    }

    private static boolean isIdentPart(char c) {
        return Character.isLetterOrDigit(c) || c == '_';
    }

    private static boolean isHex(char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    }

    private static String parentDir(String path) {
        int slash = path.lastIndexOf('/');
        return slash > 0 ? path.substring(0, slash) : "";
    }

    private static String normalizeJoin(String dir, String rel) {
        List<String> parts = new ArrayList<>();
        if (!dir.isEmpty()) {
            parts.addAll(Arrays.asList(dir.split("/")));
        }
        for (String seg : rel.split("/")) {
            if (seg.isEmpty() || ".".equals(seg)) {
                continue;
            }
            if ("..".equals(seg)) {
                if (!parts.isEmpty()) parts.remove(parts.size() - 1);
            } else {
                parts.add(seg);
            }
        }
        return String.join("/", parts);
    }
}
