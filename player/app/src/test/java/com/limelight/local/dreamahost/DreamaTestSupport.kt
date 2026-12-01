package com.limelight.local.dreamahost

import org.bouncycastle.asn1.x500.X500Name
import org.bouncycastle.asn1.x509.SubjectPublicKeyInfo
import org.bouncycastle.cert.X509v3CertificateBuilder
import org.bouncycastle.cert.jcajce.JcaX509CertificateConverter
import org.bouncycastle.jce.provider.BouncyCastleProvider
import org.bouncycastle.operator.jcajce.JcaContentSignerBuilder
import java.math.BigInteger
import java.security.KeyFactory
import java.security.KeyPairGenerator
import java.security.PrivateKey
import java.security.SecureRandom
import java.security.cert.X509Certificate
import java.security.spec.PKCS8EncodedKeySpec
import java.util.Date
import java.util.zip.Deflater

/** Test-only helpers shared by the Dreama Host tests. */
object DreamaTestSupport {
    private val bc = BouncyCastleProvider()

    class TestIdentity(override val certificate: X509Certificate, override val privateKey: PrivateKey) : ClientIdentity {
        val fingerprint: ByteArray get() = Fingerprint.of(certificate)
    }

    /**
     * BouncyCastle-built self-signed RSA-2048 certificate. With [bcKey] the private key is re-parsed by
     * the BC provider, mirroring AndroidCryptoProvider at runtime.
     */
    fun identity(cn: String, bcKey: Boolean = false): TestIdentity {
        val kpg = KeyPairGenerator.getInstance("RSA")
        kpg.initialize(2048, SecureRandom())
        val kp = kpg.generateKeyPair()
        val now = System.currentTimeMillis()
        val builder = X509v3CertificateBuilder(
            X500Name("CN=$cn"), BigInteger(64, SecureRandom()).abs(), Date(now - 60_000L), Date(now + 86_400_000L),
            X500Name("CN=$cn"), SubjectPublicKeyInfo.getInstance(kp.public.encoded),
        )
        val signer = JcaContentSignerBuilder("SHA256withRSA").setProvider(bc).build(kp.private)
        val cert = JcaX509CertificateConverter().setProvider(bc).getCertificate(builder.build(signer))
        val key = if (bcKey) KeyFactory.getInstance("RSA", bc).generatePrivate(PKCS8EncodedKeySpec(kp.private.encoded))
        else kp.private
        return TestIdentity(cert, key)
    }

    /** Mac-side encoder for DEPTH frame data: header + (DEFLATE_UP or NONE) samples. */
    fun encodeDepth(width: Int, height: Int, q: ByteArray, lo: Float, hi: Float, codec: Int = 1,
                    kind: Int = 0, modelMs10: Int = 0): ByteArray {
        val header = DepthDataHeader(width, height, kind, 0, codec, 0, lo, hi, modelMs10).encode()
        val body = if (codec == DepthDataHeader.CODEC_NONE) q else deflateRaw(DepthCodec.filterUp(q, width, height))
        return header + body
    }

    fun deflateRaw(data: ByteArray, level: Int = 6): ByteArray {
        val d = Deflater(level, true)
        d.setInput(data)
        d.finish()
        val out = java.io.ByteArrayOutputStream()
        val buf = ByteArray(4096)
        while (!d.finished()) {
            val n = d.deflate(buf)
            out.write(buf, 0, n)
        }
        d.end()
        return out.toByteArray()
    }

    /** Splits a frame per spec: every fragment but the last is exactly ceil(size / count) bytes. */
    fun fragment(
        stream: SeqCounter,
        frameId: Long,
        data: ByteArray,
        flags: Int,
        captureTimeNs: Long,
        hostDelayUs: Long = 0,
        maxChunk: Int = DreamaProtocol.MAX_FRAGMENT_DATA,
        screenIndex: Int = 0,
    ): List<Fragment> {
        val count = maxOf(1, (data.size + maxChunk - 1) / maxChunk)
        val chunk = (data.size + count - 1) / count
        return List(count) { i ->
            val off = i * chunk
            val len = if (i < count - 1) chunk else data.size - chunk * (count - 1)
            Fragment(stream.next(), frameId, i, count, flags, captureTimeNs, hostDelayUs, data.size.toLong(),
                data, off, len, screenIndex)
        }
    }

    class SeqCounter {
        private var v = 0L
        fun next(): Long = ++v
    }

    /** Deterministic frame content so receivers can verify bytes. */
    fun frameBytes(frameId: Long, size: Int): ByteArray {
        val r = java.util.Random(frameId * 7919 + size)
        return ByteArray(size).also { r.nextBytes(it) }
    }

    fun depthSamples(frameId: Long, w: Int, h: Int): ByteArray =
        ByteArray(w * h) { i -> ((i % w) * 3 + (i / w) + frameId.toInt()).toByte() }

    fun bytes(hex: String): ByteArray = Hex.decode(hex)
}
