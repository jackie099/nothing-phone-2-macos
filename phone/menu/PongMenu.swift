// SPDX-License-Identifier: BSD-2-Clause-Patent
// The phone's own switches in the menu bar: the torch, the lights on the back, and whether the desktop turns with the phone.
// The charge limit is in System Settings > Battery.
// Everything goes through the kernel's switches (sysctl), which the desktop's user may set; build.sh makes the app.
import SwiftUI

func number(_ name: String) -> Int? {
    var value: Int32 = 0, size = MemoryLayout<Int32>.size
    return sysctlbyname(name, &value, &size, nil, 0) == 0 ? Int(value) : nil
}
func set(_ name: String, _ number: Int) -> Bool {
    var value = Int32(number)
    return sysctlbyname(name, nil, nil, &value, MemoryLayout<Int32>.size) == 0
}

// A light with a brightness: its switch counts to `most`; 0 is off. The brightness is remembered, but a light never comes on by itself.
@MainActor @Observable final class Light {
    let name: String, most: Int, key: String
    private(set) var level = 0
    private(set) var there = false
    var share: Double {didSet {UserDefaults.standard.set(share, forKey: key); if on {send(steps)}}}
    init(_ name: String, most: Int, first: Double) {
        self.name = name; self.most = most; key = name + ".brightness"
        share = UserDefaults.standard.object(forKey: key) as? Double ?? first
        look()
    }
    private var steps: Int {max(1, Int((share * Double(most)).rounded()))}
    var on: Bool {level > 0}
    func turn(_ on: Bool) {send(on ? steps : 0)}
    private func send(_ value: Int) {if value != level {_ = set(name, value); look()}}
    func look() {let now = number(name); there = now != nil; if level != now ?? 0 {level = now ?? 0}}
}

// A choice that stays: the kernel forgets it at every start, so it is told again.
@MainActor @Observable final class Choice {
    let name: String, chosen: Int
    let there: Bool
    private(set) var on: Bool
    init(_ name: String, chosen: Int = 1) {
        self.name = name; self.chosen = chosen; there = number(name) != nil
        on = UserDefaults.standard.bool(forKey: name)
        if on {_ = set(name, chosen)}
    }
    func turn(_ on: Bool) {if set(name, on ? chosen : 0) {self.on = on; UserDefaults.standard.set(on, forKey: name)}}
}

@MainActor @Observable final class Phone {
    let torch = Light("kern.pong_torch", most: 100, first: 0.4), back = Light("kern.pong_glyph", most: 128, first: 0.5)
    let lock = Choice("kern.pong_rotation_lock")
    // The torch goes off by itself when it gets too hot: the icon has to follow while it is on.
    func watch() async {while torch.on {try? await Task.sleep(for: .seconds(2)); torch.look()}}
}

struct Name: View {
    let title: String, symbol: String
    var body: some View {
        HStack(spacing: 8) {Image(systemName: symbol).frame(width: 22); Text(title)}.frame(maxWidth: .infinity, alignment: .leading)
    }
}

struct LightRow: View {
    let title: String, symbol: String
    @Bindable var light: Light
    var body: some View {
        VStack(spacing: 6) {
            Toggle(isOn: Binding(get: {light.on}, set: {light.turn($0)})) {Name(title: title, symbol: symbol)}
            // Always there: the panel keeps the height it had when it opened. While the light is off it only sets how bright it will be.
            Slider(value: $light.share, in: 0.02...1) {Text("\(title) brightness")} minimumValueLabel: {Image(systemName: "sun.min")} maximumValueLabel: {Image(systemName: "sun.max")}
                .labelsHidden().foregroundStyle(.secondary).opacity(light.on ? 1 : 0.6)
        }
        .padding(.vertical, 4)
    }
}

struct ChoiceRow: View {
    let title: String, symbol: String
    let choice: Choice
    var body: some View {
        Toggle(isOn: Binding(get: {choice.on}, set: {choice.turn($0)})) {Name(title: title, symbol: symbol)}.frame(minHeight: 36)
    }
}

struct Panel: View {
    let phone: Phone
    var body: some View {
        VStack(spacing: 8) {
            if phone.torch.there {LightRow(title: "Torch", symbol: "flashlight.on.fill", light: phone.torch); Divider()}
            if phone.back.there {LightRow(title: "Back Lights", symbol: "light.max", light: phone.back); Divider()}
            if phone.lock.there {ChoiceRow(title: "Lock Rotation", symbol: "lock.rotation", choice: phone.lock)}
        }
        .toggleStyle(.switch).controlSize(.large).padding(14).frame(width: 260).fixedSize()      // else the window takes the least height it can get
        .onAppear {phone.torch.look(); phone.back.look()}
    }
}

@main struct PongMenu: App {
    @State private var phone = Phone()
    var body: some Scene {
        MenuBarExtra {Panel(phone: phone)} label: {
            Image(systemName: phone.torch.on ? "flashlight.on.fill" : "flashlight.off.fill").accessibilityLabel("Phone")
                .task(id: phone.torch.on) {await phone.watch()}
        }
        .menuBarExtraStyle(.window)
    }
}
