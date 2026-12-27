import com.android.apksig.ApkSigner;
import com.android.apksig.ApkVerifier;
import java.io.File;
import java.io.FileInputStream;
import java.nio.file.Files;
import java.security.KeyStore;
import java.security.PrivateKey;
import java.security.cert.X509Certificate;
import java.util.List;

/** Signs the app and checks it as a phone does: IN OUT KEYSTORE PASSWORD-FILE MIN-SDK (build.py runs it). */
public class Sign {
    public static void main(String[] a) throws Exception {
        char[] word = Files.readString(new File(a[3]).toPath()).trim().toCharArray();
        KeyStore ks = KeyStore.getInstance("PKCS12");
        try (FileInputStream f = new FileInputStream(a[2])) { ks.load(f, word); }
        int min = Integer.parseInt(a[4]);
        ApkSigner.SignerConfig who = new ApkSigner.SignerConfig.Builder("mechbay", (PrivateKey) ks.getKey("mechbay", word),
                List.of((X509Certificate) ks.getCertificate("mechbay"))).build();
        new ApkSigner.Builder(List.of(who)).setInputApk(new File(a[0])).setOutputApk(new File(a[1])).setMinSdkVersion(min)
                .setV1SigningEnabled(false).setV2SigningEnabled(true).setV3SigningEnabled(true).build().sign();
        ApkVerifier.Result r = new ApkVerifier.Builder(new File(a[1])).setMinCheckedPlatformVersion(min).build().verify();
        if (!r.isVerified()) throw new Exception("the signature does not verify: " + r.getAllErrors());
    }
}
