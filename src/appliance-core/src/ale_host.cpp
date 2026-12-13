// See ale_host.h.
#include "ale_host.h"

#include "station_view.h"

namespace pna {

bool AleHost::service_on(const std::string& name) const {
    const Services* s = services();
    const Service* sv = s ? s->find(name) : nullptr;
    return sv && sv->worked;
}

std::vector<std::string> AleHost::services_on() const {
    std::vector<std::string> out;
    if (const Services* s = services())
        for (const Service* x : s->all())
            if (service_on(x->name)) out.push_back(x->name);
    return out;
}

bool AleHost::gale_key_fitted(std::string* why) {
    const sv::Fitted f = sv::gale_key_fitted(*this);
    if (why) *why = f.why;
    return f.fitted;
}

}  // namespace pna
