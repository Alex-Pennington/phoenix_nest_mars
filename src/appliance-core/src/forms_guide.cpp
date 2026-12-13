// The guide's pages for the forms (guide.h, FormPages): one page per form,
// made from its template.
#include "forms.h"
#include "guide.h"

namespace pna {
namespace forms {

namespace {

guide::Page form_page(const forms::Template& t) {
    using guide::Page;
    Page p;
    p.id = "FORM-" + t.id;
    p.title = t.title;
    p.kind = "form";
    p.screens = {p.id};
    p.source = "form " + t.id;
    p.help = "Tab next field  Enter send  Esc back  ? guide";
    std::string text = t.summary;
    if (!t.fields.empty()) text += "\n\nWhat goes in each box:";
    for (auto& f : t.fields) {
        text += "\n\n" + f.label + (f.required ? " (needed)" : "") + ":";
        if (!f.help.empty()) text += "\n" + f.help;
        else if (!f.choices.empty()) {
            std::string c;
            for (auto& ch : f.choices) c += (c.empty() ? "" : ", ") + (ch.label.empty() ? ch.value : ch.label);
            text += "\nOne of: " + c + ".";
        }
        if (f.secret) text += "\nNever shown again once entered.";
    }
    p.text = text;
    for (auto& n : t.next) p.see.push_back("FORM-" + n);
    return p;
}

}  // namespace

std::vector<guide::FormPages::Entry> Library::guide_pages() const {
    std::vector<guide::FormPages::Entry> out;
    for (auto& e : list()) out.push_back({form_page(e.t), e.origin});
    return out;
}

std::optional<guide::FormPages::Entry> Library::guide_page(const std::string& form_id) const {
    if (auto e = get(form_id)) return guide::FormPages::Entry{form_page(e->t), e->origin};
    return std::nullopt;
}

}  // namespace forms
}  // namespace pna
