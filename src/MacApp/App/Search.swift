// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import SwiftUI

struct SearchField: NSViewRepresentable {
    let model: AppModel
    @Binding var chosen: Int?
    @Binding var searching: Bool

    private final class Field: NSTextField {
        var focused: (() -> Void)?
        override func becomeFirstResponder() -> Bool {
            let took = super.becomeFirstResponder()
            if took { focused?() }
            return took
        }
    }

    func makeNSView(context: Context) -> NSTextField {
        let field = Field()
        field.focused = { [coordinator = context.coordinator] in coordinator.parent.searching = true }
        field.isBordered = false
        field.drawsBackground = false
        field.focusRingType = .none
        field.font = .systemFont(ofSize: TextStyle.body.size)
        field.lineBreakMode = .byTruncatingTail
        field.cell?.isScrollable = true
        field.delegate = context.coordinator
        return field
    }

    func updateNSView(_ field: NSTextField, context: Context) {
        context.coordinator.parent = self
        let look = context.environment.look
        field.textColor = look.nsColor(.textFillColorPrimary)
        field.placeholderAttributedString = NSAttributedString(
            string: model.words("Search_Box.PlaceholderText"),
            attributes: [.foregroundColor: look.nsColor(.textFillColorSecondary), .font: field.font!])
        field.setAccessibilityLabel(model.words("Search_Box.AutomationProperties.Name"))
        if field.stringValue != model.searchText { field.stringValue = model.searchText }
        if context.coordinator.asked != model.searchAsked {
            context.coordinator.asked = model.searchAsked
            DispatchQueue.main.async { field.window?.makeFirstResponder(field) }
        }
    }

    func makeCoordinator() -> Coordinator { Coordinator(self) }

    @MainActor
    final class Coordinator: NSObject, NSTextFieldDelegate {
        var parent: SearchField
        var asked = 0

        init(_ parent: SearchField) { self.parent = parent }

        func controlTextDidChange(_ notification: Notification) {
            guard let field = notification.object as? NSTextField else { return }
            parent.chosen = nil
            parent.model.search(field.stringValue)
        }

        func controlTextDidEndEditing(_ notification: Notification) {
            parent.searching = false
            parent.model.closeSuggestions()
        }

        func control(_ control: NSControl, textView: NSTextView, doCommandBy selector: Selector) -> Bool {
            let model = parent.model, count = parent.model.suggestions.count
            switch selector {
            case #selector(NSResponder.moveDown(_:)) where count > 0:
                parent.chosen = ((parent.chosen ?? -1) + 1) % count
            case #selector(NSResponder.moveUp(_:)) where count > 0:
                parent.chosen = ((parent.chosen ?? count) - 1 + count) % count
            case #selector(NSResponder.insertNewline(_:)):
                if let chosen = parent.chosen, chosen < count { model.take(model.suggestions[chosen]) } else { model.submitSearch() }
                control.window?.makeFirstResponder(nil)
            case #selector(NSResponder.cancelOperation(_:)):
                if count > 0 { model.closeSuggestions() } else { control.window?.makeFirstResponder(nil) }
            default: return false
            }
            return true
        }
    }
}

struct SuggestionList: View {
    let model: AppModel
    @Binding var chosen: Int?
    @Environment(\.look) private var look

    var body: some View {
        VStack(spacing: 2) {
            ForEach(model.suggestions) { suggestion in
                Button { model.take(suggestion) } label: {
                    HStack(spacing: 12) {
                        VStack(alignment: .leading, spacing: 0) {
                            Text(suggestion.title).font(TextStyle.body.font)
                            if !suggestion.subtitle.isEmpty {
                                Text(suggestion.subtitle).font(TextStyle.caption.font)
                                    .foregroundStyle(look.color(.textFillColorSecondary))
                            }
                        }
                        .lineLimit(1)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        Text(suggestion.group).font(TextStyle.caption.font).foregroundStyle(look.color(.textFillColorSecondary))
                    }
                    .padding(.horizontal, 11)
                    .padding(.vertical, 6)
                    .frame(minHeight: 40)
                }
                .buttonStyle(SubtleButtonStyle(selected: chosen == suggestion.id))
                .accessibilityElement(children: .combine)
            }
        }
        .padding(4)
        .background(look.color(.solidBackgroundFillColorTertiary), in: RoundedRectangle(cornerRadius: Corner.overlay))
        .overlay { RoundedRectangle(cornerRadius: Corner.overlay).strokeBorder(look.color(.surfaceStrokeColorFlyout)) }
        .shadow(color: .black.opacity(0.2), radius: 8, y: 4)
    }
}
