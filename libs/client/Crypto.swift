import CryptoKit
import Foundation

// CryptoKit behind the C functions in VeinCore.h. The scheme is that of libs/common/seal.c.

private final class KeyBox {
    let key: SymmetricKey
    init(_ p: UnsafePointer<UInt8>) { key = SymmetricKey(data: UnsafeRawBufferPointer(start: p, count: 32)) }
}

@_cdecl("vc_keypair")
func vcKeypair(_ secret: UnsafeMutablePointer<UInt8>, _ pub: UnsafeMutablePointer<UInt8>) {
    let k = Curve25519.KeyAgreement.PrivateKey()
    k.rawRepresentation.copyBytes(to: secret, count: 32)
    k.publicKey.rawRepresentation.copyBytes(to: pub, count: 32)
}

@_cdecl("vc_derive")
func vcDerive(_ secret: UnsafePointer<UInt8>, _ peer: UnsafePointer<UInt8>, _ psk: UnsafePointer<UInt8>,
              _ clientPub: UnsafePointer<UInt8>, _ serverPub: UnsafePointer<UInt8>, _ out: UnsafeMutablePointer<UInt8>) -> Bool {
    guard let mine = try? Curve25519.KeyAgreement.PrivateKey(rawRepresentation: Data(bytes: secret, count: 32)),
          let theirs = try? Curve25519.KeyAgreement.PublicKey(rawRepresentation: Data(bytes: peer, count: 32)),
          let shared = try? mine.sharedSecretFromKeyAgreement(with: theirs) else { return false }
    let input = shared.withUnsafeBytes { Data($0) } + Data(bytes: psk, count: 32)
    let salt = Data(bytes: clientPub, count: 32) + Data(bytes: serverPub, count: 32)
    let keys = HKDF<SHA256>.deriveKey(inputKeyMaterial: SymmetricKey(data: input), salt: salt, info: Data("vein 1 keys".utf8), outputByteCount: 64)
    keys.withUnsafeBytes { out.update(from: $0.bindMemory(to: UInt8.self).baseAddress!, count: 64) }
    return true
}

@_cdecl("vc_hmac")
func vcHmac(_ key: UnsafePointer<UInt8>, _ msg: UnsafePointer<UInt8>, _ len: Int, _ out: UnsafeMutablePointer<UInt8>) {
    let mac = HMAC<SHA256>.authenticationCode(for: Data(bytes: msg, count: len), using: SymmetricKey(data: UnsafeRawBufferPointer(start: key, count: 32)))
    mac.withUnsafeBytes { out.update(from: $0.bindMemory(to: UInt8.self).baseAddress!, count: 32) }
}

@_cdecl("vc_equal")
func vcEqual(_ a: UnsafePointer<UInt8>, _ b: UnsafePointer<UInt8>, _ len: Int) -> Bool {
    var diff: UInt8 = 0
    for i in 0..<len { diff |= a[i] ^ b[i] }
    return diff == 0
}

@_cdecl("vc_key_new")
func vcKeyNew(_ key: UnsafePointer<UInt8>) -> UnsafeMutableRawPointer { Unmanaged.passRetained(KeyBox(key)).toOpaque() }

@_cdecl("vc_key_free")
func vcKeyFree(_ key: UnsafeMutableRawPointer) { Unmanaged<KeyBox>.fromOpaque(key).release() }

@_cdecl("vc_seal")
func vcSeal(_ key: UnsafeRawPointer, _ nonce: UnsafePointer<UInt8>, _ aad: UnsafePointer<UInt8>, _ aadLen: Int,
            _ data: UnsafeMutablePointer<UInt8>, _ len: Int, _ tag: UnsafeMutablePointer<UInt8>) -> Bool {
    let k = Unmanaged<KeyBox>.fromOpaque(key).takeUnretainedValue().key
    guard let n = try? AES.GCM.Nonce(data: UnsafeRawBufferPointer(start: nonce, count: 12)),
          let box = try? AES.GCM.seal(UnsafeRawBufferPointer(start: data, count: len), using: k, nonce: n,
                                      authenticating: UnsafeRawBufferPointer(start: aad, count: aadLen)) else { return false }
    box.ciphertext.copyBytes(to: data, count: len)
    box.tag.copyBytes(to: tag, count: 16)
    return true
}

@_cdecl("vc_open")
func vcOpen(_ key: UnsafeRawPointer, _ nonce: UnsafePointer<UInt8>, _ aad: UnsafePointer<UInt8>, _ aadLen: Int,
            _ data: UnsafeMutablePointer<UInt8>, _ len: Int, _ tag: UnsafePointer<UInt8>) -> Bool {
    let k = Unmanaged<KeyBox>.fromOpaque(key).takeUnretainedValue().key
    guard let n = try? AES.GCM.Nonce(data: UnsafeRawBufferPointer(start: nonce, count: 12)),
          let box = try? AES.GCM.SealedBox(nonce: n, ciphertext: UnsafeRawBufferPointer(start: data, count: len),
                                           tag: UnsafeRawBufferPointer(start: tag, count: 16)),
          let plain = try? AES.GCM.open(box, using: k, authenticating: UnsafeRawBufferPointer(start: aad, count: aadLen)) else { return false }
    plain.copyBytes(to: data, count: len)
    return true
}
