#include "registry/AdapterBase.h"

#include <google/protobuf/any.pb.h>
#include <google/protobuf/unknown_field_set.h>

#include <stdexcept>

namespace zion::client {

std::vector<std::string> chosen_tests(const std::vector<uint8_t>& config_bytes,
                                      std::vector<std::string> available) {
    google::protobuf::Any any;
    google::protobuf::UnknownFieldSet config;  // read without the module's proto
    if (!any.ParseFromArray(config_bytes.data(), static_cast<int>(config_bytes.size())) ||
        !config.ParseFromString(any.value())) {
        throw std::runtime_error("unreadable module config");
    }
    std::vector<std::string> names;
    for (int i = 0; i < config.field_count(); ++i) {
        const auto& f = config.field(i);
        if (f.number() == 1 && f.type() == google::protobuf::UnknownField::TYPE_LENGTH_DELIMITED)
            names.emplace_back(f.length_delimited());
    }
    return names.empty() ? available : names;
}

} // namespace zion::client
