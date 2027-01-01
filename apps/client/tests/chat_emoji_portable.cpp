// c++ -std=c++20 -I. apps/client/tests/chat_emoji_portable.cpp -o chat_emoji_test
#include "apps/client/match_chat_emoji.hpp"

#include <cassert>
#include <iostream>

using namespace aimval;

int main()
{
    const auto all = ChatEmojiGlyphs{}.set();
    const auto display = [](std::string_view raw, const ChatEmojiGlyphs& glyphs) {
        std::string result;
        append_chat_display(result, raw, glyphs);
        return result;
    };
    assert(display(":happy: (:laugh:) :sad:! :heart: :gg: :thumbsup:", all) ==
           "\xEE\x80\x80 (\xEE\x80\x81) \xEE\x80\x82! \xEE\x80\x83 \xEE\x80\x84 \xEE\x80\x85");
    assert(display(":smile:\t:joy:\n:cry: :thumbsdown: :fire: :party: :wave:", all) ==
           "\xEE\x80\x80\t\xEE\x80\x81\n\xEE\x80\x82 \xEE\x80\x86 \xEE\x80\x87 \xEE\x80\x88 \xEE\x80\x89");
    constexpr std::string_view literal = ":unknown: :Happy: ::happy:: :happy :happy::sad: x:happy: "
        "12:34 https://host/(:happy:)?q=:gg: host.test/:heart: mailto::happy: "
        "<:happy:> &lt;:gg:&gt; @:happy: :th\xC3\xBCmbsup: )))";
    assert(display(literal, all) == literal);
    constexpr std::string_view mixed = "\xC3\xA9 :happy: \xE6\xBC\xA2\xF0\x9F\x8C\x8E :laugh:";
    assert(display(mixed, ChatEmojiGlyphs{}.set(0)) ==
           "\xC3\xA9 \xEE\x80\x80 \xE6\xBC\xA2\xF0\x9F\x8C\x8E :laugh:");
    assert(display(mixed, {}) == mixed);
    assert(display("\xEE\x80\x80", all) == "\xEF\xBF\xBD");
    std::string prefix = "[Match] ";
    append_chat_literal(prefix, ":happy: ");
    append_chat_display(prefix, ":happy:", all);
    assert(prefix == "[Match] :happy: \xEE\x80\x80");

    std::string full;
    for (int i = 0; i < 62; ++i) full += ":happy: ";
    full += " end";
    assert(full.size() == 500);
    assert(display(full, all).size() == 252);
    assert(full.starts_with(":happy: ") && display(full, {}) == full);
    std::cout << "Chat shortcode boundaries, UTF-8 and 500-byte history passed\n";
}
