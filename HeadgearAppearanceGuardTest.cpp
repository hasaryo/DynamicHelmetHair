#include "HeadgearAppearanceGuard.h"
#include <array>
#include <cstdlib>
#include <iostream>
struct Form {};
struct Part { const Form* item{}; const Form* addon{}; bool partClone{}; };
int main() {
    Form helmet,wig,addon,secondary,foreign;
    std::array<Part,4> parts{};
    auto owns=[&](const Form* a){return a==&addon || a==&secondary;};
    auto replaced=[&] {return DynamicHelmetHair::Compatibility::AppearanceReplaced(parts,&helmet,owns);};
    auto check=[](bool ok){if(!ok)std::abort();};
    check(!replaced()); // Loading: no evidence of replacement.
    parts[0]={&helmet,&addon,true};check(!replaced());
    parts[1]={&helmet,&secondary,true};check(!replaced()); // Multi-addon helmet.
    parts[2]={&wig,&foreign,true};check(!replaced()); // Unrelated equipment.
    parts[1]={&helmet,&foreign,false};check(!replaced()); // No attached clone.
    parts[1]={&helmet,nullptr,true};check(!replaced()); // Incomplete staging.
    parts[1]={&helmet,&foreign,true};check(replaced()); // Helmet ID, wig addon.
    check(!DynamicHelmetHair::Compatibility::AppearanceReplaced(parts,static_cast<const Form*>(nullptr),owns));
    parts[1]={&helmet,&secondary,true};check(!replaced()); // Original returns.
    std::cout << "9 headgear appearance guard checks passed\n";
}
