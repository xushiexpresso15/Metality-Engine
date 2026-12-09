package dev.metality.shader;

/**
 * 當載入之光影包的 {@code pack.json} 版本或 Shader ABI 與目前 Metality 引擎不相容時拋出。
 */
public final class IncompatibleShaderPackException extends IllegalStateException {

    private final ShaderPackCompatibility.Result result;

    public IncompatibleShaderPackException(ShaderPackCompatibility.Result result) {
        super(result != null ? result.detailMessage() : "Incompatible shader pack");
        this.result = result;
    }

    public ShaderPackCompatibility.Result result() {
        return result;
    }
}
