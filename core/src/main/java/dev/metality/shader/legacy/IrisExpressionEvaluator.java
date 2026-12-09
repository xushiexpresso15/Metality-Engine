package dev.metality.shader.legacy;

import dev.metality.shader.legacy.IrisPropertiesAndOptionParser.CustomUniformDecl;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * Evaluates OptiFine / Iris {@code variable.<type>.<name>} and {@code uniform.<type>.<name>}
 * expressions from {@code shaders.properties} into a deterministic {@code vec4 _metality_customU[64]}
 * block with zero per-frame allocations.
 */
public final class IrisExpressionEvaluator {

    public static final int MAX_CUSTOM_SLOTS = 64;

    public record CustomUniformSlot(
            int slotIndex,
            String glslType,
            String name
    ) {}

    public interface FrameInputProvider {
        float[] gbufferModelView();
        float[] gbufferModelViewInverse();
        float[] gbufferProjection();
        float[] gbufferProjectionInverse();
        float[] shadowModelView();
        float[] shadowModelViewInverse();
        float[] shadowProjection();
        float[] shadowProjectionInverse();
        float[] cameraPosition();
        float[] previousCameraPosition();
        float[] sunPosition();
        float[] moonPosition();
        float[] shadowLightPosition();
        float[] upPosition();
        float[] skyColor();
        float[] fogColor();
        float viewWidth();
        float viewHeight();
        float aspectRatio();
        float near();
        float far();
        float frameTime();
        float frameTimeCounter();
        int frameCounter();
        int worldTime();
        int worldDay();
        int moonPhase();
        float sunAngle();
        float shadowAngle();
        float rainStrength();
        float wetness();
        int eyeBrightnessX();
        int eyeBrightnessY();
        int eyeBrightnessSmoothX();
        int eyeBrightnessSmoothY();
        int isEyeInWater();
        float eyeAltitude();
        float blindness();
        float nightVision();
        float darknessFactor();
        float darknessLightFactor();
        float screenBrightness();
        float playerMood();
        float endFlashIntensity();
        int biomeId();
        int biomeCategory();
        int biomePrecipitation();
        boolean isAlive();
    }

    private sealed interface Expr {
        double evalScalar(EvalCtx ctx);
        default void evalVec(EvalCtx ctx, double[] out4) {
            double s = evalScalar(ctx);
            out4[0] = s; out4[1] = 0.0; out4[2] = 0.0; out4[3] = 1.0;
        }
        default boolean isVec(EvalCtx ctx) { return false; }
    }

    private record ConstExpr(double val) implements Expr {
        @Override public double evalScalar(EvalCtx ctx) { return val; }
    }

    private record VarRefExpr(String name, String field0, String field1) implements Expr {
        @Override public double evalScalar(EvalCtx ctx) { return ctx.lookupScalar(name, field0, field1); }
        @Override public void evalVec(EvalCtx ctx, double[] out4) { ctx.lookupVec(name, out4); }
        @Override public boolean isVec(EvalCtx ctx) { return field0 == null && ctx.isVecVar(name); }
    }

    private record UnaryExpr(String op, Expr a) implements Expr {
        @Override public double evalScalar(EvalCtx ctx) {
            double v = a.evalScalar(ctx);
            return switch (op) {
                case "-" -> -v;
                case "!" -> (Math.abs(v) <= 1e-12) ? 1.0 : 0.0;
                default -> v;
            };
        }
    }

    private record BinaryExpr(String op, Expr a, Expr b) implements Expr {
        @Override public double evalScalar(EvalCtx ctx) {
            if ("&&".equals(op)) {
                return (Math.abs(a.evalScalar(ctx)) > 1e-12 && Math.abs(b.evalScalar(ctx)) > 1e-12) ? 1.0 : 0.0;
            }
            if ("||".equals(op)) {
                return (Math.abs(a.evalScalar(ctx)) > 1e-12 || Math.abs(b.evalScalar(ctx)) > 1e-12) ? 1.0 : 0.0;
            }
            double l = a.evalScalar(ctx);
            double r = b.evalScalar(ctx);
            return switch (op) {
                case "+" -> l + r;
                case "-" -> l - r;
                case "*" -> l * r;
                case "/" -> Math.abs(r) > 1e-20 ? (l / r) : 0.0;
                case "%" -> Math.abs(r) > 1e-20 ? (l % r) : 0.0;
                case "<" -> l < r ? 1.0 : 0.0;
                case "<=" -> l <= r ? 1.0 : 0.0;
                case ">" -> l > r ? 1.0 : 0.0;
                case ">=" -> l >= r ? 1.0 : 0.0;
                case "==" -> Math.abs(l - r) < 1e-9 ? 1.0 : 0.0;
                case "!=" -> Math.abs(l - r) >= 1e-9 ? 1.0 : 0.0;
                default -> 0.0;
            };
        }
    }

    private record CallExpr(String fn, List<Expr> args, int implicitSmoothId) implements Expr {
        @Override public boolean isVec(EvalCtx ctx) {
            return "vec2".equals(fn) || "vec3".equals(fn) || "vec4".equals(fn) || "if".equals(fn);
        }

        @Override public void evalVec(EvalCtx ctx, double[] out4) {
            if ("vec2".equals(fn) || "vec3".equals(fn) || "vec4".equals(fn)) {
                out4[0] = args.size() > 0 ? args.get(0).evalScalar(ctx) : 0.0;
                out4[1] = args.size() > 1 ? args.get(1).evalScalar(ctx) : out4[0];
                out4[2] = args.size() > 2 ? args.get(2).evalScalar(ctx) : 0.0;
                out4[3] = args.size() > 3 ? args.get(3).evalScalar(ctx) : 1.0;
                return;
            }
            if ("if".equals(fn) && args.size() >= 3) {
                boolean cond = Math.abs(args.get(0).evalScalar(ctx)) > 1e-12;
                (cond ? args.get(1) : args.get(2)).evalVec(ctx, out4);
                return;
            }
            double s = evalScalar(ctx);
            out4[0] = s; out4[1] = 0.0; out4[2] = 0.0; out4[3] = 1.0;
        }

        @Override public double evalScalar(EvalCtx ctx) {
            switch (fn) {
                case "if" -> {
                    for (int i = 0; i + 1 < args.size(); i += 2) {
                        if (Math.abs(args.get(i).evalScalar(ctx)) > 1e-12) {
                            return args.get(i + 1).evalScalar(ctx);
                        }
                    }
                    return (args.size() % 2 == 1) ? args.getLast().evalScalar(ctx) : 0.0;
                }
                case "clamp" -> {
                    double v = args.get(0).evalScalar(ctx);
                    double lo = args.get(1).evalScalar(ctx);
                    double hi = args.get(2).evalScalar(ctx);
                    return Math.max(lo, Math.min(hi, v));
                }
                case "min" -> {
                    double m = Double.POSITIVE_INFINITY;
                    for (Expr e : args) m = Math.min(m, e.evalScalar(ctx));
                    return Double.isFinite(m) ? m : 0.0;
                }
                case "max" -> {
                    double m = Double.NEGATIVE_INFINITY;
                    for (Expr e : args) m = Math.max(m, e.evalScalar(ctx));
                    return Double.isFinite(m) ? m : 0.0;
                }
                case "mix", "lerp" -> {
                    double a = args.get(0).evalScalar(ctx);
                    double b = args.get(1).evalScalar(ctx);
                    double t = args.get(2).evalScalar(ctx);
                    return a + (b - a) * t;
                }
                case "abs" -> { return Math.abs(args.get(0).evalScalar(ctx)); }
                case "sin" -> { return Math.sin(args.get(0).evalScalar(ctx)); }
                case "cos" -> { return Math.cos(args.get(0).evalScalar(ctx)); }
                case "tan" -> { return Math.tan(args.get(0).evalScalar(ctx)); }
                case "asin" -> { return Math.asin(Math.clamp(args.get(0).evalScalar(ctx), -1.0, 1.0)); }
                case "acos" -> { return Math.acos(Math.clamp(args.get(0).evalScalar(ctx), -1.0, 1.0)); }
                case "atan" -> { return Math.atan(args.get(0).evalScalar(ctx)); }
                case "atan2" -> { return Math.atan2(args.get(0).evalScalar(ctx), args.get(1).evalScalar(ctx)); }
                case "sqrt" -> { return Math.sqrt(Math.max(0.0, args.get(0).evalScalar(ctx))); }
                case "pow" -> { return Math.pow(args.get(0).evalScalar(ctx), args.get(1).evalScalar(ctx)); }
                case "exp" -> { return Math.exp(args.get(0).evalScalar(ctx)); }
                case "log" -> { return Math.log(Math.max(1e-12, args.get(0).evalScalar(ctx))); }
                case "floor" -> { return Math.floor(args.get(0).evalScalar(ctx)); }
                case "ceil" -> { return Math.ceil(args.get(0).evalScalar(ctx)); }
                case "round" -> { return Math.rint(args.get(0).evalScalar(ctx)); }
                case "frac", "fract" -> {
                    double v = args.get(0).evalScalar(ctx);
                    return v - Math.floor(v);
                }
                case "fmod", "mod" -> {
                    double a = args.get(0).evalScalar(ctx);
                    double b = args.get(1).evalScalar(ctx);
                    return Math.abs(b) > 1e-20 ? (a - b * Math.floor(a / b)) : 0.0;
                }
                case "sign" -> { return Math.signum(args.get(0).evalScalar(ctx)); }
                case "torad" -> { return Math.toRadians(args.get(0).evalScalar(ctx)); }
                case "todeg" -> { return Math.toDegrees(args.get(0).evalScalar(ctx)); }
                case "between" -> {
                    double v = args.get(0).evalScalar(ctx);
                    return (v >= args.get(1).evalScalar(ctx) && v <= args.get(2).evalScalar(ctx)) ? 1.0 : 0.0;
                }
                case "equals" -> {
                    return Math.abs(args.get(0).evalScalar(ctx) - args.get(1).evalScalar(ctx)) <= args.get(2).evalScalar(ctx) ? 1.0 : 0.0;
                }
                case "in" -> {
                    double target = args.get(0).evalScalar(ctx);
                    for (int i = 1; i < args.size(); ++i) {
                        if (Math.abs(target - args.get(i).evalScalar(ctx)) < 0.5) return 1.0;
                    }
                    return 0.0;
                }
                case "smooth" -> {
                    int sid;
                    double target;
                    double fadeUp;
                    double fadeDown;
                    if (args.size() >= 4) {
                        sid = (int) Math.round(args.get(0).evalScalar(ctx));
                        target = args.get(1).evalScalar(ctx);
                        fadeUp = args.get(2).evalScalar(ctx);
                        fadeDown = args.get(3).evalScalar(ctx);
                    } else if (args.size() >= 3) {
                        sid = implicitSmoothId;
                        target = args.get(0).evalScalar(ctx);
                        fadeUp = args.get(1).evalScalar(ctx);
                        fadeDown = args.get(2).evalScalar(ctx);
                    } else {
                        return args.isEmpty() ? 0.0 : args.get(0).evalScalar(ctx);
                    }
                    return ctx.evalSmooth(sid, target, fadeUp, fadeDown);
                }
                case "vec2", "vec3", "vec4" -> { return args.isEmpty() ? 0.0 : args.get(0).evalScalar(ctx); }
                default -> { return 0.0; }
            }
        }
    }

    private record CompiledDecl(
            boolean isUniform,
            String glslType,
            String name,
            int slotIndex,
            Expr ast
    ) {}

    private final List<CompiledDecl> decls;
    private final Map<String, CustomUniformSlot> uniformSlotsByName;
    private final Map<Integer, Double> smoothStates = new HashMap<>();
    private final EvalCtx ctx = new EvalCtx();

    public IrisExpressionEvaluator(List<CustomUniformDecl> declarations) {
        List<CompiledDecl> compiled = new ArrayList<>();
        Map<String, CustomUniformSlot> slots = new LinkedHashMap<>();
        int nextSlot = 0;
        int nextImplicitSmoothId = -1000;
        if (declarations != null) {
            for (CustomUniformDecl d : declarations) {
                int slot = -1;
                if (d.isUniform()) {
                    CustomUniformSlot existing = slots.get(d.name());
                    if (existing != null) {
                        slot = existing.slotIndex();
                    } else if (nextSlot < MAX_CUSTOM_SLOTS) {
                        slot = nextSlot++;
                        slots.put(d.name(), new CustomUniformSlot(slot, d.glslType(), d.name()));
                    }
                }
                int[] smoothCounter = {nextImplicitSmoothId};
                Expr ast = new Parser(d.expression(), smoothCounter).parseExpr();
                nextImplicitSmoothId = smoothCounter[0];
                compiled.add(new CompiledDecl(d.isUniform(), d.glslType(), d.name(), slot, ast));
            }
        }
        this.decls = List.copyOf(compiled);
        this.uniformSlotsByName = Collections.unmodifiableMap(slots);
    }

    public Map<String, CustomUniformSlot> uniformSlots() {
        return uniformSlotsByName;
    }

    public void evaluateAll(FrameInputProvider inputs, float[] outCustomVec4Array256) {
        if (outCustomVec4Array256 == null || decls.isEmpty()) {
            return;
        }
        ctx.reset(inputs, smoothStates);
        double[] v4 = ctx.tmpVec4;
        for (CompiledDecl decl : decls) {
            if ("vec2".equals(decl.glslType) || "vec3".equals(decl.glslType) || "vec4".equals(decl.glslType)) {
                decl.ast.evalVec(ctx, v4);
                ctx.setVarVec(decl.name, v4[0], v4[1], v4[2], v4[3]);
                if (decl.slotIndex >= 0) {
                    int base = decl.slotIndex * 4;
                    outCustomVec4Array256[base] = (float) v4[0];
                    outCustomVec4Array256[base + 1] = (float) v4[1];
                    outCustomVec4Array256[base + 2] = (float) v4[2];
                    outCustomVec4Array256[base + 3] = (float) v4[3];
                }
            } else {
                double s = decl.ast.evalScalar(ctx);
                if (!Double.isFinite(s)) s = 0.0;
                ctx.setVarScalar(decl.name, s);
                if (decl.slotIndex >= 0) {
                    int base = decl.slotIndex * 4;
                    outCustomVec4Array256[base] = (float) s;
                    outCustomVec4Array256[base + 1] = 0.0f;
                    outCustomVec4Array256[base + 2] = 0.0f;
                    outCustomVec4Array256[base + 3] = 0.0f;
                }
            }
        }
    }

    public void resetSmoothState() {
        smoothStates.clear();
    }

    private static final class EvalCtx {
        FrameInputProvider in;
        Map<Integer, Double> smoothStates;
        final Map<String, double[]> vars = new HashMap<>(64);
        final double[] tmpVec4 = new double[4];

        void reset(FrameInputProvider in, Map<Integer, Double> smoothStates) {
            this.in = in;
            this.smoothStates = smoothStates;
            vars.clear();
        }

        void setVarScalar(String name, double v) {
            double[] arr = vars.computeIfAbsent(name, _ -> new double[4]);
            arr[0] = v; arr[1] = v; arr[2] = v; arr[3] = v;
        }

        void setVarVec(String name, double x, double y, double z, double w) {
            double[] arr = vars.computeIfAbsent(name, _ -> new double[4]);
            arr[0] = x; arr[1] = y; arr[2] = z; arr[3] = w;
        }

        boolean isVecVar(String name) {
            return vars.containsKey(name) || switch (name) {
                case "cameraPosition", "previousCameraPosition", "sunPosition", "moonPosition",
                     "shadowLightPosition", "upPosition", "skyColor", "fogColor", "eyeBrightness",
                     "eyeBrightnessSmooth" -> true;
                default -> false;
            };
        }

        void lookupVec(String name, double[] out4) {
            double[] local = vars.get(name);
            if (local != null) {
                System.arraycopy(local, 0, out4, 0, 4);
                return;
            }
            out4[0] = 0.0; out4[1] = 0.0; out4[2] = 0.0; out4[3] = 1.0;
            switch (name) {
                case "cameraPosition" -> copy3(in.cameraPosition(), out4);
                case "previousCameraPosition" -> copy3(in.previousCameraPosition(), out4);
                case "sunPosition" -> copy3(in.sunPosition(), out4);
                case "moonPosition" -> copy3(in.moonPosition(), out4);
                case "shadowLightPosition" -> copy3(in.shadowLightPosition(), out4);
                case "upPosition" -> copy3(in.upPosition(), out4);
                case "skyColor" -> copy3(in.skyColor(), out4);
                case "fogColor" -> copy3(in.fogColor(), out4);
                case "eyeBrightness" -> { out4[0] = in.eyeBrightnessX(); out4[1] = in.eyeBrightnessY(); }
                case "eyeBrightnessSmooth" -> { out4[0] = in.eyeBrightnessSmoothX(); out4[1] = in.eyeBrightnessSmoothY(); }
                default -> {}
            }
        }

        double lookupScalar(String name, String f0, String f1) {
            if (f0 != null && f1 != null) {
                float[] mat = switch (name) {
                    case "gbufferModelView" -> in.gbufferModelView();
                    case "gbufferModelViewInverse" -> in.gbufferModelViewInverse();
                    case "gbufferProjection" -> in.gbufferProjection();
                    case "gbufferProjectionInverse" -> in.gbufferProjectionInverse();
                    case "shadowModelView" -> in.shadowModelView();
                    case "shadowModelViewInverse" -> in.shadowModelViewInverse();
                    case "shadowProjection" -> in.shadowProjection();
                    case "shadowProjectionInverse" -> in.shadowProjectionInverse();
                    default -> null;
                };
                if (mat != null && mat.length >= 16) {
                    int c = Integer.parseInt(f0);
                    int r = Integer.parseInt(f1);
                    if (c >= 0 && c < 4 && r >= 0 && r < 4) {
                        return mat[c * 4 + r];
                    }
                }
                return 0.0;
            }
            if (f0 != null) {
                int idx = switch (f0) {
                    case "x", "r", "0" -> 0;
                    case "y", "g", "1" -> 1;
                    case "z", "b", "2" -> 2;
                    case "w", "a", "3" -> 3;
                    default -> 0;
                };
                lookupVec(name, tmpVec4);
                return tmpVec4[idx];
            }
            double[] local = vars.get(name);
            if (local != null) {
                return local[0];
            }
            if (name.startsWith("BIOME_")) {
                return biomeConstValue(name);
            }
            return switch (name) {
                case "viewWidth" -> in.viewWidth();
                case "viewHeight" -> in.viewHeight();
                case "aspectRatio" -> in.aspectRatio();
                case "near" -> in.near();
                case "far" -> in.far();
                case "frameTime" -> in.frameTime();
                case "frameTimeCounter" -> in.frameTimeCounter();
                case "frameCounter" -> in.frameCounter();
                case "worldTime" -> in.worldTime();
                case "worldDay" -> in.worldDay();
                case "moonPhase" -> in.moonPhase();
                case "sunAngle" -> in.sunAngle();
                case "shadowAngle" -> in.shadowAngle();
                case "rainStrength" -> in.rainStrength();
                case "wetness" -> in.wetness();
                case "isEyeInWater" -> in.isEyeInWater();
                case "eyeAltitude" -> in.eyeAltitude();
                case "blindness" -> in.blindness();
                case "nightVision" -> in.nightVision();
                case "darknessFactor" -> in.darknessFactor();
                case "darknessLightFactor" -> in.darknessLightFactor();
                case "screenBrightness" -> in.screenBrightness();
                case "playerMood" -> in.playerMood();
                case "endFlashIntensity" -> in.endFlashIntensity();
                case "biome" -> in.biomeId();
                case "biome_category" -> in.biomeCategory();
                case "biome_precipitation" -> in.biomePrecipitation();
                case "is_alive" -> in.isAlive() ? 1.0 : 0.0;
                case "pi", "PI" -> Math.PI;
                case "true" -> 1.0;
                case "false" -> 0.0;
                default -> 0.0;
            };
        }

        double evalSmooth(int id, double target, double timeUp, double timeDown) {
            Double prev = smoothStates.get(id);
            if (prev == null) {
                smoothStates.put(id, target);
                return target;
            }
            double halfLife = (target > prev) ? timeUp : timeDown;
            double dt = Math.max(0.0001, in.frameTime());
            double next;
            if (halfLife <= 1e-4) {
                next = target;
            } else {
                double factor = 1.0 - Math.exp(-dt / Math.max(halfLife * 0.5, 1e-4));
                next = prev + (target - prev) * factor;
            }
            smoothStates.put(id, next);
            return next;
        }

        private static void copy3(float[] src, double[] out4) {
            if (src != null && src.length >= 3) {
                out4[0] = src[0]; out4[1] = src[1]; out4[2] = src[2];
                out4[3] = src.length >= 4 ? src[3] : 1.0;
            }
        }

        private static double biomeConstValue(String name) {
            return switch (name) {
                case "BIOME_NETHER_WASTES" -> 8;
                case "BIOME_CRIMSON_FOREST" -> 171;
                case "BIOME_WARPED_FOREST" -> 172;
                case "BIOME_BASALT_DELTAS" -> 173;
                case "BIOME_SOUL_SAND_VALLEY" -> 170;
                case "BIOME_PALE_GARDEN" -> 200;
                case "BIOME_SULFUR_CAVES" -> 201;
                case "BIOME_SNOWY_PLAINS", "BIOME_SNOWY_TAIGA", "BIOME_SNOWY_SLOPES",
                     "BIOME_FROZEN_PEAKS", "BIOME_JAGGED_PEAKS", "BIOME_GROVE", "BIOME_FROZEN_RIVER",
                     "BIOME_FROZEN_OCEAN", "BIOME_DEEP_FROZEN_OCEAN", "BIOME_SNOWY_BEACH", "BIOME_ICE_SPIKES" -> 12;
                case "BIOME_DESERT" -> 2;
                case "BIOME_CHERRY_GROVE" -> 185;
                case "BIOME_LUSH_CAVES" -> 174;
                case "BIOME_DEEP_DARK" -> 184;
                case "BIOME_SWAMP" -> 6;
                case "BIOME_MANGROVE_SWAMP" -> 183;
                case "BIOME_MUSHROOM_FIELDS" -> 14;
                case "BIOME_JUNGLE", "BIOME_SPARSE_JUNGLE", "BIOME_BAMBOO_JUNGLE" -> 21;
                default -> Math.abs(name.hashCode() % 1000) + 1000;
            };
        }
    }

    private static final class Parser {
        private final String s;
        private final int[] smoothCounter;
        private int pos = 0;

        Parser(String s, int[] smoothCounter) {
            this.s = s != null ? s : "";
            this.smoothCounter = smoothCounter;
        }

        Expr parseExpr() { return parseOr(); }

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

        private Expr parseOr() {
            Expr v = parseAnd();
            while (match("||")) v = new BinaryExpr("||", v, parseAnd());
            return v;
        }

        private Expr parseAnd() {
            Expr v = parseEq();
            while (match("&&")) v = new BinaryExpr("&&", v, parseEq());
            return v;
        }

        private Expr parseEq() {
            Expr v = parseRel();
            while (true) {
                if (match("==")) v = new BinaryExpr("==", v, parseRel());
                else if (match("!=")) v = new BinaryExpr("!=", v, parseRel());
                else break;
            }
            return v;
        }

        private Expr parseRel() {
            Expr v = parseAdd();
            while (true) {
                if (match("<=")) v = new BinaryExpr("<=", v, parseAdd());
                else if (match(">=")) v = new BinaryExpr(">=", v, parseAdd());
                else if (match("<")) v = new BinaryExpr("<", v, parseAdd());
                else if (match(">")) v = new BinaryExpr(">", v, parseAdd());
                else break;
            }
            return v;
        }

        private Expr parseAdd() {
            Expr v = parseMul();
            while (true) {
                if (match("+")) v = new BinaryExpr("+", v, parseMul());
                else if (match("-")) v = new BinaryExpr("-", v, parseMul());
                else break;
            }
            return v;
        }

        private Expr parseMul() {
            Expr v = parseUnary();
            while (true) {
                if (match("*")) v = new BinaryExpr("*", v, parseUnary());
                else if (match("/")) v = new BinaryExpr("/", v, parseUnary());
                else if (match("%")) v = new BinaryExpr("%", v, parseUnary());
                else break;
            }
            return v;
        }

        private Expr parseUnary() {
            if (match("!")) return new UnaryExpr("!", parseUnary());
            if (match("-")) return new UnaryExpr("-", parseUnary());
            if (match("+")) return parseUnary();
            return parsePrimary();
        }

        private Expr parsePrimary() {
            skipWs();
            if (pos >= s.length()) return new ConstExpr(0.0);
            if (s.charAt(pos) == '(') {
                ++pos;
                Expr inner = parseExpr();
                match(")");
                return inner;
            }
            int start = pos;
            char c = s.charAt(pos);
            if (Character.isDigit(c) || c == '.') {
                while (pos < s.length() && (Character.isDigit(s.charAt(pos)) || s.charAt(pos) == '.')) ++pos;
                if (pos < s.length() && (s.charAt(pos) == 'e' || s.charAt(pos) == 'E')) {
                    ++pos;
                    if (pos < s.length() && (s.charAt(pos) == '+' || s.charAt(pos) == '-')) ++pos;
                    while (pos < s.length() && Character.isDigit(s.charAt(pos))) ++pos;
                }
                String num = s.substring(start, pos);
                while (pos < s.length() && (s.charAt(pos) == 'f' || s.charAt(pos) == 'F')) ++pos;
                try {
                    return new ConstExpr(Double.parseDouble(num));
                } catch (NumberFormatException e) {
                    return new ConstExpr(0.0);
                }
            }
            if (Character.isLetter(c) || c == '_') {
                while (pos < s.length() && (Character.isLetterOrDigit(s.charAt(pos)) || s.charAt(pos) == '_')) ++pos;
                String id = s.substring(start, pos);
                if (match("(")) {
                    List<Expr> args = new ArrayList<>();
                    skipWs();
                    if (pos < s.length() && s.charAt(pos) != ')') {
                        do {
                            args.add(parseExpr());
                        } while (match(","));
                    }
                    match(")");
                    int impId = "smooth".equals(id) ? (--smoothCounter[0]) : 0;
                    return new CallExpr(id, args, impId);
                }
                String f0 = null;
                String f1 = null;
                if (match(".")) {
                    skipWs();
                    int fStart = pos;
                    while (pos < s.length() && (Character.isLetterOrDigit(s.charAt(pos)) || s.charAt(pos) == '_')) ++pos;
                    f0 = s.substring(fStart, pos);
                    if (match(".")) {
                        skipWs();
                        int f2Start = pos;
                        while (pos < s.length() && (Character.isLetterOrDigit(s.charAt(pos)) || s.charAt(pos) == '_')) ++pos;
                        f1 = s.substring(f2Start, pos);
                    }
                }
                return new VarRefExpr(id, f0, f1);
            }
            ++pos;
            return new ConstExpr(0.0);
        }
    }
}
