#include "translation/prompt_builder.hpp"

namespace st::translation {

std::string normalize_source_language(std::string_view sourceLanguage) {
    if (sourceLanguage.empty() || sourceLanguage == "auto" || sourceLanguage == "自动检测") {
        return "自动检测";
    }
    return std::string(sourceLanguage);
}

std::string normalize_target_language(std::string_view targetLanguage) {
    if (targetLanguage.empty() || targetLanguage == "auto" || targetLanguage == "自动检测") {
        return "简体中文";
    }
    return std::string(targetLanguage);
}

std::string build_desktop_prompt(std::string_view sourceText,
                                 std::string_view targetLanguage,
                                 std::string_view sourceLanguage) {
    const std::string target = normalize_target_language(targetLanguage);
    const std::string source = normalize_source_language(sourceLanguage);
    std::string out;
    out.reserve(source.size() + target.size() + sourceText.size() + 96);
    if (source == "自动检测") {
        out += "将以下文本翻译为";
    } else {
        out += "将以下";
        out += source;
        out += "文本翻译为";
    }
    out += target;
    out += "，注意只需要输出翻译后的结果，不要额外解释：\n\n";
    out += sourceText;
    return out;
}

std::vector<st::domain::ChatMessage> build_desktop_messages(
    std::string_view sourceText,
    std::string_view targetLanguage,
    std::string_view sourceLanguage) {
    return {st::domain::ChatMessage{
        "user",
        build_desktop_prompt(sourceText, targetLanguage, sourceLanguage),
    }};
}

std::string normalize_source_for_cache(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r') {
            if (i + 1 < text.size() && text[i + 1] == '\n') {
                continue;
            }
            out.push_back('\n');
        } else {
            out.push_back(text[i]);
        }
    }
    const auto is_ws = [](char ch) {
        return ch == ' ' || ch == '\t' || ch == '\n';
    };
    std::size_t start = 0;
    while (start < out.size() && is_ws(out[start])) {
        ++start;
    }
    std::size_t end = out.size();
    while (end > start && is_ws(out[end - 1])) {
        --end;
    }
    return out.substr(start, end - start);
}

}  // namespace st::translation
