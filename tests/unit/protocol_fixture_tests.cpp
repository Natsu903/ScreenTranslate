#include <boost/json.hpp>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_set>

namespace {

namespace json = boost::json;

std::unordered_set<std::string> load_contract_message_types() {
    const std::filesystem::path contractPath =
        std::filesystem::path(reinterpret_cast<const char8_t*>(ST_CONTRACTS_DIR)) / "protocol_v1.json";
    std::ifstream ifs(contractPath, std::ios::binary);
    if (!ifs.is_open()) {
        return {};
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    boost::system::error_code ec;
    json::value doc = json::parse(oss.str(), ec);
    if (ec || !doc.is_object()) {
        return {};
    }
    const auto& enumArr =
        doc.as_object().at("properties").as_object().at("type").as_object().at("enum").as_array();
    std::unordered_set<std::string> out;
    for (const auto& v : enumArr) {
        if (v.is_string()) {
            out.insert(std::string(v.as_string()));
        }
    }
    return out;
}

bool validate_protocol_v1_message(const json::value& val,
                                  const std::unordered_set<std::string>& allowedTypes) {
    if (!val.is_object()) return false;
    const auto& obj = val.as_object();

    const auto* pv = obj.if_contains("protocolVersion");
    if (!pv || !pv->is_int64() || pv->as_int64() != 1) return false;

    const auto* reqId = obj.if_contains("requestId");
    if (!reqId || !reqId->is_string() || reqId->as_string().empty() ||
        reqId->as_string().size() > 128) {
        return false;
    }

    const auto* typeVal = obj.if_contains("type");
    if (!typeVal || !typeVal->is_string()) return false;
    const std::string typeStr(typeVal->as_string());
    if (!allowedTypes.contains(typeStr)) return false;

    const auto* gen = obj.if_contains("uiGeneration");
    if (!gen || !gen->is_int64()) return false;
    if (typeStr == "ui.hello") {
        if (gen->as_int64() < 0) return false;
    } else {
        if (gen->as_int64() < 1) return false;
    }

    if (typeStr == "settings.patch") {
        const auto* baseRev = obj.if_contains("baseRevision");
        if (!baseRev || !baseRev->is_int64() || baseRev->as_int64() < 0) return false;
    }

    const auto* payload = obj.if_contains("payload");
    if (!payload || !payload->is_object()) return false;

    return true;
}

}  // namespace

TEST(ProtocolV1FixtureTest, ValidatesValidAndRejectsInvalidFixtures) {
    const auto allowedTypes = load_contract_message_types();
    ASSERT_FALSE(allowedTypes.empty());
    EXPECT_TRUE(allowedTypes.contains("session.clear"));
    EXPECT_TRUE(allowedTypes.contains("translation.failed"));
    EXPECT_TRUE(allowedTypes.contains("ui.disposing"));
    EXPECT_TRUE(allowedTypes.contains("clipboard.result"));
    EXPECT_TRUE(allowedTypes.contains("api.rotateKeyResult"));
    EXPECT_TRUE(allowedTypes.contains("model.validateResult"));
    EXPECT_TRUE(allowedTypes.contains("diagnostics.runOcrSelfTest"));

    const std::filesystem::path fixturePath =
        std::filesystem::path(reinterpret_cast<const char8_t*>(ST_FIXTURES_DIR)) / "protocol_v1_messages.json";
    std::ifstream ifs(fixturePath, std::ios::binary);
    ASSERT_TRUE(ifs.is_open()) << "Missing fixture: " << fixturePath.string();

    std::ostringstream oss;
    oss << ifs.rdbuf();
    boost::system::error_code ec;
    json::value doc = json::parse(oss.str(), ec);
    ASSERT_FALSE(ec);
    ASSERT_TRUE(doc.is_object());

    const auto& root = doc.as_object();
    const auto& validArr = root.at("valid").as_array();
    EXPECT_FALSE(validArr.empty());
    for (const auto& item : validArr) {
        EXPECT_TRUE(validate_protocol_v1_message(item, allowedTypes))
            << "Expected valid: " << json::serialize(item);
    }

    const auto& invalidArr = root.at("invalid").as_array();
    EXPECT_FALSE(invalidArr.empty());
    for (const auto& item : invalidArr) {
        const auto& msg = item.as_object().at("message");
        EXPECT_FALSE(validate_protocol_v1_message(msg, allowedTypes))
            << "Expected invalid: " << json::serialize(msg);
    }
}
