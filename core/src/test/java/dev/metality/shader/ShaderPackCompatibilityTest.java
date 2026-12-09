package dev.metality.shader;

import dev.metality.api.shader.ShaderPackFormat;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

import static org.junit.jupiter.api.Assertions.*;

final class ShaderPackCompatibilityTest {

    @Test
    void semverOrdersPrereleasesAndReleasesCorrectly() {
        assertTrue(ShaderPackCompatibility.compareVersions("0.1.0-beta.1", "0.1.0-beta.2") < 0);
        assertTrue(ShaderPackCompatibility.compareVersions("0.1.0-beta.2", "0.1.0-rc.1") < 0);
        assertTrue(ShaderPackCompatibility.compareVersions("0.1.0-rc.1", "0.1.0") < 0);
        assertTrue(ShaderPackCompatibility.compareVersions("0.1.0", "0.2.0") < 0);
        assertEquals(0, ShaderPackCompatibility.compareVersions("v0.1.0-beta.2", "0.1.0-beta.2"));
    }

    @Test
    void acceptsBeta2Abi2ManifestAndRejectsMismatches() {
        assertEquals("0.1.0-beta.2", ShaderPackCompatibility.engineVersion());
        assertEquals(2, ShaderPackCompatibility.currentShaderAbi());

        var beta2Ok = ShaderPackCompatibility.evaluateManifestJson("""
                {
                  "id": "meteor-dusk",
                  "name": "Meteor Dusk",
                  "version": "0.1.0-beta.2",
                  "shaderAbi": 2,
                  "engineMinVersion": "0.1.0-beta.2"
                }
                """, "meteor-dusk");
        assertTrue(beta2Ok.isCompatible());
        assertEquals(ShaderPackCompatibility.Status.COMPATIBLE, beta2Ok.status());

        var futureAbi = ShaderPackCompatibility.evaluateManifestJson("""
                {
                  "name": "Future Pack",
                  "version": "2.0.0",
                  "shaderAbi": 99,
                  "engineMinVersion": "0.1.0-beta.2"
                }
                """, "future");
        assertFalse(futureAbi.isCompatible());
        assertEquals(ShaderPackCompatibility.Status.INCOMPATIBLE_ENGINE_TOO_OLD, futureAbi.status());
        assertTrue(futureAbi.detailMessage().contains("ABI v99"));

        var legacyAbi1 = ShaderPackCompatibility.evaluateManifestJson("""
                {
                  "name": "Old Pack",
                  "version": "0.1.0-beta.1",
                  "shaderAbi": 1,
                  "engineMinVersion": "0.1.0-beta.1"
                }
                """, "old");
        assertFalse(legacyAbi1.isCompatible());
        assertEquals(ShaderPackCompatibility.Status.INCOMPATIBLE_PACK_TOO_OLD, legacyAbi1.status());

        var implicitBeta1 = ShaderPackCompatibility.evaluateManifestJson("""
                {
                  "name": "Legacy Beta 1 Dusk",
                  "version": "0.1.0-beta.1",
                  "engineMinVersion": "0.1.0-beta.1"
                }
                """, "legacy-b1");
        assertFalse(implicitBeta1.isCompatible());
        assertEquals(ShaderPackCompatibility.Status.INCOMPATIBLE_PACK_TOO_OLD, implicitBeta1.status());
        assertEquals(1, implicitBeta1.declaredShaderAbi());

        var newerMinEngine = ShaderPackCompatibility.evaluateManifestJson("""
                {
                  "name": "Too New",
                  "shaderAbi": 2,
                  "engineMinVersion": "0.2.0"
                }
                """, "too-new");
        assertFalse(newerMinEngine.isCompatible());
        assertEquals(ShaderPackCompatibility.Status.INCOMPATIBLE_ENGINE_TOO_OLD, newerMinEngine.status());

        var oldMaxEngine = ShaderPackCompatibility.evaluateManifestJson("""
                {
                  "name": "Max Beta 1",
                  "shaderAbi": 2,
                  "engineMaxVersion": "0.1.0-beta.1"
                }
                """, "max-b1");
        assertFalse(oldMaxEngine.isCompatible());
        assertEquals(ShaderPackCompatibility.Status.INCOMPATIBLE_PACK_TOO_OLD, oldMaxEngine.status());
    }

    @Test
    void scansUndeclaredDirectoriesAndRejectsIncompatibleZipAndDirs(@TempDir Path tempDir) throws IOException {
        Path undeclaredDir = tempDir.resolve("dev-pack");
        Files.createDirectories(undeclaredDir);
        Files.writeString(undeclaredDir.resolve("pack.ts"), "// dev pack\n", StandardCharsets.UTF_8);

        var undeclaredRes = ShaderPackCompatibility.evaluate(undeclaredDir, ShaderPackFormat.APERTURE_TS);
        assertTrue(undeclaredRes.isCompatible());
        assertEquals(ShaderPackCompatibility.Status.COMPATIBLE_UNDECLARED, undeclaredRes.status());

        Path incompatibleZip = tempDir.resolve("bad-zip-pack.zip");
        try (ZipOutputStream zos = new ZipOutputStream(Files.newOutputStream(incompatibleZip))) {
            zos.putNextEntry(new ZipEntry("bad-zip-pack/shaders/final.fsh"));
            zos.write("// dummy\n".getBytes(StandardCharsets.UTF_8));
            zos.closeEntry();
            zos.putNextEntry(new ZipEntry("bad-zip-pack/pack.json"));
            zos.write("""
                    {
                      "name": "Bad Zip Pack",
                      "shaderAbi": 1,
                      "engineMinVersion": "0.1.0-beta.1"
                    }
                    """.getBytes(StandardCharsets.UTF_8));
            zos.closeEntry();
        }

        var zipRes = ShaderPackCompatibility.evaluate(incompatibleZip, ShaderPackFormat.LEGACY_IRIS_GLSL);
        assertFalse(zipRes.isCompatible());
        assertThrows(IncompatibleShaderPackException.class,
                () -> ShaderPackCompatibility.verifyOrThrow(incompatibleZip, ShaderPackFormat.LEGACY_IRIS_GLSL));

        var scanned = ShaderPackScanner.scan(tempDir, null);
        assertEquals(2, scanned.size());
        var zipDiscovered = scanned.stream().filter(p -> p.id().equals("bad-zip-pack.zip")).findFirst().orElseThrow();
        assertFalse(zipDiscovered.compatible());
    }

    @Test
    void verifiesFirstPartyMeteorPacksAreCompatibleWithCurrentEngine() {
        for (String prop : new String[]{"metality.meteor.dusk.pack", "metality.meteor.zenith.pack"}) {
            String p = System.getProperty(prop);
            assertNotNull(p, "Missing system property " + prop);
            Path dir = Path.of(p);
            var res = ShaderPackCompatibility.evaluate(dir, ShaderPackFormat.APERTURE_TS);
            assertTrue(res.isCompatible(), () -> "Expected compatible first-party pack at " + dir + ": " + res.detailMessage());
            assertEquals(ShaderPackCompatibility.Status.COMPATIBLE, res.status());
            assertEquals(2, res.declaredShaderAbi());
        }
    }
}
