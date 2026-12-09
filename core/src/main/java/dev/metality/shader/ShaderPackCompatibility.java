package dev.metality.shader;

import dev.metality.api.shader.ShaderPackFormat;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Properties;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * 評估光影包 {@code pack.json} 與目前 Metality 引擎及 Shader Platform ABI 的相容性。
 * <p>
 * 規則：
 * <ul>
 *   <li>無 {@code pack.json}（例如開發測試包或傳統 Iris/OptiFine 光影包）視為未宣告版本，允許載入。</li>
 *   <li>若宣告 {@code shaderAbi}：必須落在 {@code [minSupportedShaderAbi, currentShaderAbi]} 範圍內。</li>
 *   <li>若未宣告 {@code shaderAbi} 但 {@code engineMinVersion < 0.1.0-beta.2}：判定為舊版 Beta 1 光影包（推斷 ABI v1），明確拒絕並提示升級光影包。</li>
 *   <li>若宣告 {@code engineMinVersion} / {@code engineMaxVersion}：目前引擎版本必須符合上下限。</li>
 * </ul>
 */
public final class ShaderPackCompatibility {

    private static final String DEFAULT_ENGINE_VERSION = "0.1.0-beta.2";
    private static final int DEFAULT_SHADER_ABI_CURRENT = 2;
    private static final int DEFAULT_SHADER_ABI_MIN = 2;
    private static final String BETA2_MIN_VERSION = "0.1.0-beta.2";

    private static final String ENGINE_VERSION;
    private static final int CURRENT_SHADER_ABI;
    private static final int MIN_SUPPORTED_SHADER_ABI;

    static {
        Properties props = new Properties();
        try (InputStream in = ShaderPackCompatibility.class.getResourceAsStream("/metality-engine.properties")) {
            if (in != null) {
                props.load(in);
            }
        } catch (IOException ignored) {
            // Fall back to compile-time defaults if resource cannot be read
        }
        String ver = props.getProperty("engine.version", DEFAULT_ENGINE_VERSION).trim();
        ENGINE_VERSION = (ver.isEmpty() || ver.contains("${")) ? DEFAULT_ENGINE_VERSION : ver;
        CURRENT_SHADER_ABI = parseIntProp(props.getProperty("shader.abi.current"), DEFAULT_SHADER_ABI_CURRENT);
        MIN_SUPPORTED_SHADER_ABI = parseIntProp(props.getProperty("shader.abi.min"), DEFAULT_SHADER_ABI_MIN);
    }

    public enum Status {
        COMPATIBLE,
        COMPATIBLE_UNDECLARED,
        INCOMPATIBLE_ENGINE_TOO_OLD,
        INCOMPATIBLE_PACK_TOO_OLD,
        INVALID_MANIFEST
    }

    public record Result(
            Status status,
            String packName,
            String packVersion,
            Integer declaredShaderAbi,
            String engineMinVersion,
            String engineMaxVersion,
            String shortReason,
            String detailMessage
    ) {
        public boolean isCompatible() {
            return status == Status.COMPATIBLE || status == Status.COMPATIBLE_UNDECLARED;
        }
    }

    private ShaderPackCompatibility() {}

    public static String engineVersion() {
        return ENGINE_VERSION;
    }

    public static int currentShaderAbi() {
        return CURRENT_SHADER_ABI;
    }

    public static int minSupportedShaderAbi() {
        return MIN_SUPPORTED_SHADER_ABI;
    }

    public static Result compatibleDefault(String packName) {
        return new Result(
                Status.COMPATIBLE_UNDECLARED,
                packName != null ? packName : "",
                "",
                null,
                "",
                "",
                "",
                ""
        );
    }

    public static Result evaluate(Path packPath, ShaderPackFormat format) {
        String fallbackName = (packPath != null && packPath.getFileName() != null)
                ? stripZip(packPath.getFileName().toString())
                : "ShaderPack";
        if (packPath == null || !Files.exists(packPath)) {
            return compatibleDefault(fallbackName);
        }
        String manifestJson = readPackJson(packPath);
        if (manifestJson == null) {
            return compatibleDefault(fallbackName);
        }
        return evaluateManifestJson(manifestJson, fallbackName);
    }

    public static void verifyOrThrow(Path packPath, ShaderPackFormat format) {
        Result res = evaluate(packPath, format);
        if (!res.isCompatible()) {
            throw new IncompatibleShaderPackException(res);
        }
    }

    public static Result evaluateManifestJson(String jsonText, String fallbackName) {
        return evaluateManifestJsonForEngine(
                jsonText, fallbackName, ENGINE_VERSION, MIN_SUPPORTED_SHADER_ABI, CURRENT_SHADER_ABI
        );
    }

    static Result evaluateManifestJsonForEngine(
            String jsonText,
            String fallbackName,
            String engineVer,
            int minAbi,
            int maxAbi
    ) {
        String safeFallback = (fallbackName == null || fallbackName.isBlank()) ? "ShaderPack" : fallbackName;
        if (jsonText == null || jsonText.isBlank()) {
            return new Result(
                    Status.INVALID_MANIFEST, safeFallback, "", null, "", "",
                    "pack.json 為空",
                    "光影包「" + safeFallback + "」的 pack.json 內容為空，無法驗證版本相容性。"
            );
        }

        Map<String, Object> map;
        try {
            map = SimpleJsonParser.parseObject(jsonText);
        } catch (IllegalArgumentException ex) {
            return new Result(
                    Status.INVALID_MANIFEST, safeFallback, "", null, "", "",
                    "pack.json 格式錯誤",
                    "光影包「" + safeFallback + "」的 pack.json 解析失敗：" + ex.getMessage()
            );
        }

        String packName = asNonBlankString(map.get("name"), safeFallback);
        String packVer = asNonBlankString(map.get("version"), "");
        String engineMin = asNonBlankString(map.get("engineMinVersion"), "");
        String engineMax = asNonBlankString(map.get("engineMaxVersion"), "");

        Integer declaredAbi = null;
        Object abiRaw = map.get("shaderAbi");
        if (abiRaw != null) {
            if (abiRaw instanceof Number num) {
                declaredAbi = num.intValue();
            } else {
                return new Result(
                        Status.INVALID_MANIFEST, packName, packVer, null, engineMin, engineMax,
                        "shaderAbi 欄位無效",
                        "光影包「" + packName + "」的 pack.json 包含無效的非數字 shaderAbi 欄位。"
                );
            }
        }

        if (declaredAbi != null) {
            if (declaredAbi < minAbi) {
                String shortMsg = "舊版 ABI v" + declaredAbi + " (需 v" + minAbi + "+)";
                String detail = "「" + packName + "」針對舊版 Shader ABI v" + declaredAbi
                        + " 製作，而目前 Metality " + engineVer + " 僅支援 ABI v" + minAbi
                        + (minAbi == maxAbi ? "" : "~v" + maxAbi)
                        + "。請更新此光影包。";
                return new Result(Status.INCOMPATIBLE_PACK_TOO_OLD, packName, packVer, declaredAbi, engineMin, engineMax, shortMsg, detail);
            }
            if (declaredAbi > maxAbi) {
                String shortMsg = "需較新 ABI v" + declaredAbi;
                String detail = "「" + packName + "」需要較新的 Shader ABI v" + declaredAbi
                        + "，但目前 Metality " + engineVer + " 僅支援至 ABI v" + maxAbi
                        + "。請更新 Metality 引擎模組。";
                return new Result(Status.INCOMPATIBLE_ENGINE_TOO_OLD, packName, packVer, declaredAbi, engineMin, engineMax, shortMsg, detail);
            }
        } else if (!engineMin.isEmpty()) {
            SemVer parsedMin = SemVer.parse(engineMin);
            SemVer beta2 = SemVer.parse(BETA2_MIN_VERSION);
            if (parsedMin != null && beta2 != null && parsedMin.compareTo(beta2) < 0) {
                String shortMsg = "舊版 " + engineMin + " (ABI v1)";
                String detail = "「" + packName + "」為舊版 Metality " + engineMin
                        + "（ABI v1）光影包，與目前 Metality " + engineVer
                        + "（ABI v" + maxAbi + "）不相容。請下載適用 " + BETA2_MIN_VERSION + "+ 的光影包版本。";
                return new Result(Status.INCOMPATIBLE_PACK_TOO_OLD, packName, packVer, 1, engineMin, engineMax, shortMsg, detail);
            }
        }

        SemVer curEng = SemVer.parse(engineVer);
        if (!engineMin.isEmpty()) {
            SemVer minReq = SemVer.parse(engineMin);
            if (minReq == null) {
                return new Result(
                        Status.INVALID_MANIFEST, packName, packVer, declaredAbi, engineMin, engineMax,
                        "engineMinVersion 無效",
                        "光影包「" + packName + "」的 engineMinVersion「" + engineMin + "」不是有效的語意化版本。"
                );
            }
            if (curEng != null && curEng.compareTo(minReq) < 0) {
                String shortMsg = "需引擎 >= " + engineMin;
                String detail = "「" + packName + "」需要 Metality >= " + engineMin
                        + "（目前已安裝 " + engineVer + "）。請更新 Metality 引擎模組。";
                return new Result(Status.INCOMPATIBLE_ENGINE_TOO_OLD, packName, packVer, declaredAbi, engineMin, engineMax, shortMsg, detail);
            }
        }

        if (!engineMax.isEmpty()) {
            SemVer maxAllowed = SemVer.parse(engineMax);
            if (maxAllowed == null) {
                return new Result(
                        Status.INVALID_MANIFEST, packName, packVer, declaredAbi, engineMin, engineMax,
                        "engineMaxVersion 無效",
                        "光影包「" + packName + "」的 engineMaxVersion「" + engineMax + "」不是有效的語意化版本。"
                );
            }
            if (curEng != null && curEng.compareTo(maxAllowed) > 0) {
                String shortMsg = "僅限引擎 <= " + engineMax;
                String detail = "「" + packName + "」僅相容 Metality <= " + engineMax
                        + "（目前已安裝 " + engineVer + "）。請更新此光影包。";
                return new Result(Status.INCOMPATIBLE_PACK_TOO_OLD, packName, packVer, declaredAbi, engineMin, engineMax, shortMsg, detail);
            }
        }

        return new Result(Status.COMPATIBLE, packName, packVer, declaredAbi, engineMin, engineMax, "相容", "");
    }

    public static int compareVersions(String a, String b) {
        SemVer sa = SemVer.parse(a);
        SemVer sb = SemVer.parse(b);
        if (sa == null || sb == null) {
            throw new IllegalArgumentException("Invalid SemVer comparison: '" + a + "' vs '" + b + "'");
        }
        return sa.compareTo(sb);
    }

    private static String readPackJson(Path packPath) {
        if (Files.isDirectory(packPath)) {
            Path direct = packPath.resolve("pack.json");
            if (Files.isRegularFile(direct)) {
                try {
                    return Files.readString(direct, StandardCharsets.UTF_8);
                } catch (IOException ignored) {
                    return null;
                }
            }
            // Check single nested folder case (e.g. extracted archive wrapper)
            try (var children = Files.list(packPath)) {
                List<Path> dirs = children.filter(Files::isDirectory).limit(2).toList();
                if (dirs.size() == 1) {
                    Path nested = dirs.get(0).resolve("pack.json");
                    if (Files.isRegularFile(nested)) {
                        return Files.readString(nested, StandardCharsets.UTF_8);
                    }
                }
            } catch (IOException ignored) {
                return null;
            }
            return null;
        }
        String fn = packPath.getFileName() != null ? packPath.getFileName().toString().toLowerCase() : "";
        if (Files.isRegularFile(packPath) && fn.endsWith(".zip")) {
            try (ZipFile zf = new ZipFile(packPath.toFile())) {
                ZipEntry rootEntry = zf.getEntry("pack.json");
                if (rootEntry != null && !rootEntry.isDirectory()) {
                    return readZipEntryText(zf, rootEntry);
                }
                Enumeration<? extends ZipEntry> entries = zf.entries();
                ZipEntry singleNested = null;
                while (entries.hasMoreElements()) {
                    ZipEntry ze = entries.nextElement();
                    if (ze.isDirectory()) continue;
                    String norm = ze.getName().replace('\\', '/');
                    int slash = norm.indexOf('/');
                    if (slash > 0 && norm.substring(slash + 1).equals("pack.json")) {
                        if (singleNested == null) {
                            singleNested = ze;
                        } else {
                            singleNested = null;
                            break;
                        }
                    }
                }
                if (singleNested != null) {
                    return readZipEntryText(zf, singleNested);
                }
            } catch (IOException ignored) {
                return null;
            }
        }
        return null;
    }

    private static String readZipEntryText(ZipFile zf, ZipEntry entry) throws IOException {
        try (InputStream in = zf.getInputStream(entry)) {
            return new String(in.readAllBytes(), StandardCharsets.UTF_8);
        }
    }

    private static String stripZip(String name) {
        return name.toLowerCase().endsWith(".zip") ? name.substring(0, name.length() - 4) : name;
    }

    private static String asNonBlankString(Object v, String fallback) {
        if (v instanceof String s && !s.isBlank()) {
            return s.trim();
        }
        return fallback;
    }

    private static int parseIntProp(String val, int def) {
        if (val == null || val.isBlank()) {
            return def;
        }
        try {
            return Integer.parseInt(val.trim());
        } catch (NumberFormatException ignored) {
            return def;
        }
    }

    private record SemVer(int major, int minor, int patch, List<String> prerelease) implements Comparable<SemVer> {

        static SemVer parse(String raw) {
            if (raw == null) return null;
            String s = raw.trim();
            if (s.startsWith("v") || s.startsWith("V")) {
                s = s.substring(1);
            }
            int plus = s.indexOf('+');
            if (plus >= 0) {
                s = s.substring(0, plus);
            }
            if (s.isEmpty()) return null;

            String core = s;
            String pre = "";
            int dash = s.indexOf('-');
            if (dash >= 0) {
                core = s.substring(0, dash);
                pre = s.substring(dash + 1);
            }
            String[] parts = core.split("\\.", -1);
            if (parts.length == 0 || parts.length > 3) return null;
            int[] nums = new int[3];
            for (int i = 0; i < parts.length; i++) {
                if (!isDigitsOnly(parts[i])) return null;
                try {
                    nums[i] = Integer.parseInt(parts[i]);
                } catch (NumberFormatException ex) {
                    return null;
                }
            }
            List<String> preTokens = new ArrayList<>();
            if (!pre.isEmpty()) {
                for (String t : pre.split("\\.", -1)) {
                    if (t.isEmpty()) return null;
                    preTokens.add(t);
                }
            }
            return new SemVer(nums[0], nums[1], nums[2], List.copyOf(preTokens));
        }

        @Override
        public int compareTo(SemVer o) {
            Objects.requireNonNull(o);
            if (this.major != o.major) return Integer.compare(this.major, o.major);
            if (this.minor != o.minor) return Integer.compare(this.minor, o.minor);
            if (this.patch != o.patch) return Integer.compare(this.patch, o.patch);
            boolean aEmpty = this.prerelease.isEmpty();
            boolean bEmpty = o.prerelease.isEmpty();
            if (aEmpty && bEmpty) return 0;
            if (aEmpty) return 1;
            if (bEmpty) return -1;
            int n = Math.min(this.prerelease.size(), o.prerelease.size());
            for (int i = 0; i < n; i++) {
                String a = this.prerelease.get(i);
                String b = o.prerelease.get(i);
                if (a.equals(b)) continue;
                boolean aNum = isDigitsOnly(a);
                boolean bNum = isDigitsOnly(b);
                if (aNum && bNum) {
                    int cmp = Long.compare(Long.parseLong(a), Long.parseLong(b));
                    if (cmp != 0) return cmp;
                } else if (aNum != bNum) {
                    return aNum ? -1 : 1;
                } else {
                    int cmp = a.compareTo(b);
                    if (cmp != 0) return cmp;
                }
            }
            return Integer.compare(this.prerelease.size(), o.prerelease.size());
        }

        private static boolean isDigitsOnly(String s) {
            if (s.isEmpty()) return false;
            for (int i = 0; i < s.length(); i++) {
                if (!Character.isDigit(s.charAt(i))) return false;
            }
            return true;
        }
    }

    private static final class SimpleJsonParser {
        private final String s;
        private int pos;

        private SimpleJsonParser(String s) {
            this.s = s;
        }

        @SuppressWarnings("unchecked")
        static Map<String, Object> parseObject(String text) {
            SimpleJsonParser p = new SimpleJsonParser(text);
            p.skipWs();
            Object v = p.readValue();
            p.skipWs();
            if (p.pos != p.s.length()) {
                throw new IllegalArgumentException("Unexpected trailing characters at index " + p.pos);
            }
            if (!(v instanceof Map<?, ?> m)) {
                throw new IllegalArgumentException("Top-level JSON value must be an object");
            }
            return (Map<String, Object>) m;
        }

        private Object readValue() {
            skipWs();
            if (pos >= s.length()) {
                throw new IllegalArgumentException("Unexpected end of JSON");
            }
            char c = s.charAt(pos);
            return switch (c) {
                case '{' -> readObject();
                case '[' -> readArray();
                case '"' -> readString();
                case 't', 'f' -> readBoolean();
                case 'n' -> readNull();
                default -> {
                    if (c == '-' || Character.isDigit(c)) {
                        yield readNumber();
                    }
                    throw new IllegalArgumentException("Unexpected character '" + c + "' at index " + pos);
                }
            };
        }

        private Map<String, Object> readObject() {
            expect('{');
            Map<String, Object> map = new LinkedHashMap<>();
            skipWs();
            if (peek('}')) {
                pos++;
                return map;
            }
            while (true) {
                skipWs();
                if (!peek('"')) {
                    throw new IllegalArgumentException("Expected object key string at index " + pos);
                }
                String key = readString();
                skipWs();
                expect(':');
                Object val = readValue();
                map.put(key, val);
                skipWs();
                if (peek('}')) {
                    pos++;
                    return map;
                }
                expect(',');
            }
        }

        private List<Object> readArray() {
            expect('[');
            List<Object> list = new ArrayList<>();
            skipWs();
            if (peek(']')) {
                pos++;
                return list;
            }
            while (true) {
                list.add(readValue());
                skipWs();
                if (peek(']')) {
                    pos++;
                    return list;
                }
                expect(',');
            }
        }

        private String readString() {
            expect('"');
            StringBuilder sb = new StringBuilder();
            while (pos < s.length()) {
                char c = s.charAt(pos++);
                if (c == '"') {
                    return sb.toString();
                }
                if (c == '\\') {
                    if (pos >= s.length()) throw new IllegalArgumentException("Unterminated escape");
                    char esc = s.charAt(pos++);
                    switch (esc) {
                        case '"', '\\', '/' -> sb.append(esc);
                        case 'b' -> sb.append('\b');
                        case 'f' -> sb.append('\f');
                        case 'n' -> sb.append('\n');
                        case 'r' -> sb.append('\r');
                        case 't' -> sb.append('\t');
                        case 'u' -> {
                            if (pos + 4 > s.length()) throw new IllegalArgumentException("Invalid unicode escape");
                            sb.append((char) Integer.parseInt(s.substring(pos, pos + 4), 16));
                            pos += 4;
                        }
                        default -> throw new IllegalArgumentException("Invalid escape '\\" + esc + "'");
                    }
                } else {
                    sb.append(c);
                }
            }
            throw new IllegalArgumentException("Unterminated string literal");
        }

        private Number readNumber() {
            int start = pos;
            if (s.charAt(pos) == '-') pos++;
            while (pos < s.length() && Character.isDigit(s.charAt(pos))) pos++;
            boolean isFloat = false;
            if (pos < s.length() && s.charAt(pos) == '.') {
                isFloat = true;
                pos++;
                while (pos < s.length() && Character.isDigit(s.charAt(pos))) pos++;
            }
            if (pos < s.length() && (s.charAt(pos) == 'e' || s.charAt(pos) == 'E')) {
                isFloat = true;
                pos++;
                if (pos < s.length() && (s.charAt(pos) == '+' || s.charAt(pos) == '-')) pos++;
                while (pos < s.length() && Character.isDigit(s.charAt(pos))) pos++;
            }
            String num = s.substring(start, pos);
            try {
                return isFloat ? Double.parseDouble(num) : Long.parseLong(num);
            } catch (NumberFormatException ex) {
                throw new IllegalArgumentException("Invalid number '" + num + "'");
            }
        }

        private Boolean readBoolean() {
            if (s.startsWith("true", pos)) {
                pos += 4;
                return Boolean.TRUE;
            }
            if (s.startsWith("false", pos)) {
                pos += 5;
                return Boolean.FALSE;
            }
            throw new IllegalArgumentException("Invalid boolean at index " + pos);
        }

        private Object readNull() {
            if (s.startsWith("null", pos)) {
                pos += 4;
                return null;
            }
            throw new IllegalArgumentException("Invalid null at index " + pos);
        }

        private void skipWs() {
            while (pos < s.length() && Character.isWhitespace(s.charAt(pos))) {
                pos++;
            }
        }

        private boolean peek(char c) {
            return pos < s.length() && s.charAt(pos) == c;
        }

        private void expect(char expected) {
            if (pos >= s.length() || s.charAt(pos) != expected) {
                throw new IllegalArgumentException("Expected '" + expected + "' at index " + pos);
            }
            pos++;
        }
    }
}
