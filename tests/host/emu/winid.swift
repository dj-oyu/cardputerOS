// Prints the CGWindowID of the first on-screen window owned by a process whose
// name contains argv[1] (default "cardputer-emu"); used with `screencapture -l<id>`.
import CoreGraphics
import Foundation
let want = CommandLine.arguments.count > 1 ? CommandLine.arguments[1] : "cardputer-emu"
let opts: CGWindowListOption = [.optionOnScreenOnly, .excludeDesktopElements]
if let list = CGWindowListCopyWindowInfo(opts, kCGNullWindowID) as? [[String: Any]] {
    for w in list {
        let owner = w[kCGWindowOwnerName as String] as? String ?? ""
        let layer = w[kCGWindowLayer as String] as? Int ?? 0
        if owner.contains(want) && layer == 0, let id = w[kCGWindowNumber as String] as? Int {
            print(id)
            exit(0)
        }
    }
}
exit(1)
