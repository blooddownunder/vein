import Carbon.HIToolbox

/// Mac virtual key codes to Linux evdev. Command is Super, Option is Alt, right Option is AltGr.
enum MacKeys {
    private static let map: [UInt16] = [
        30, 31, 32, 33, 35, 34, 44, 45, 46, 47, 86, 48, 16, 17, 18, 19, // 0x00 A S D F H G Z X C V § B Q W E R
        21, 20, 2, 3, 4, 5, 7, 6, 13, 10, 8, 12, 9, 11, 27, 24, // 0x10 Y T 1 2 3 4 6 5 = 9 7 - 8 0 ] O
        22, 26, 23, 25, 28, 38, 36, 40, 37, 39, 43, 51, 53, 49, 50, 52, // 0x20 U [ I P Return L J ' K ; \ , / N M .
        15, 57, 41, 14, 0, 1, 126, 125, 42, 58, 56, 29, 54, 100, 97, 0, // 0x30 Tab Space ` Delete - Esc RCmd Cmd Shift Caps Opt Ctrl RShift ROpt RCtrl Fn
        187, 83, 0, 55, 0, 78, 0, 69, 0, 0, 0, 98, 96, 0, 74, 188, // 0x40 F17 . - * - + - Clear - - - / Enter - - F18
        189, 117, 82, 79, 80, 81, 75, 76, 77, 71, 190, 72, 73, 0, 0, 0, // 0x50 F19 = 0 1 2 3 4 5 6 7 F20 8 9
        63, 64, 65, 61, 66, 67, 0, 87, 0, 183, 186, 184, 0, 68, 0, 88, // 0x60 F5 F6 F7 F3 F8 F9 - F11 - F13 F16 F14 - F10 - F12
        0, 185, 110, 102, 104, 111, 62, 107, 60, 109, 59, 105, 106, 108, 103, 0, // 0x70 - F15 Help Home PgUp Del F4 End F2 PgDn F1 arrows
    ]
    private static let iso = KBGetLayoutType(Int16(LMGetKbdType())) == UInt32(kKeyboardISO)

    static func evdev(_ code: UInt16) -> UInt16? {
        // ISO keyboards swap the key left of 1 and the key left of Z.
        let c = iso && code == 10 ? 50 : iso && code == 50 ? 10 : code
        guard c < map.count, map[Int(c)] != 0 else { return nil }
        return map[Int(c)]
    }

    /// Which bit of the event's flags says that a modifier key is down.
    static func flag(_ code: UInt16) -> UInt? {
        switch code {
        case 59: 0x1
        case 56: 0x2
        case 60: 0x4
        case 55: 0x8
        case 54: 0x10
        case 58: 0x20
        case 61: 0x40
        case 62: 0x2000
        default: nil
        }
    }
}
