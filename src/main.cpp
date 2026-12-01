/****************************************************************************
 * See NOTICE for the copyright declaration for this file.
 * SPDX-License-Identifier: BSD-3-Clause
 ****************************************************************************/

#include <algorithm>
#include <array>
#include <charconv>
#include <cinttypes>
#include <cstdio>
#include <exception>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include <flight_log/data_container.hpp>
#include <flight_log/reader.hpp>

namespace {

class SummaryData : public flight_log::DataContainer {
 public:
  SummaryData() : DataContainer(StorageConfig::Header) {}

  void data(const flight_log::Data& sample) override
  {
    DataContainer::data(sample);
    ++_sample_counts[sample.msgId()];
  }

  void dropout(const flight_log::Dropout& item) override
  {
    ++_dropout_count;
    _total_dropout_ms += item.durationMs();
    _max_dropout_ms = std::max(_max_dropout_ms, uint64_t{item.durationMs()});
  }

  uint64_t sampleCount(uint16_t message_id) const
  {
    const auto count = _sample_counts.find(message_id);
    return count != _sample_counts.end() ? count->second : 0;
  }

  uint64_t dropoutCount() const { return _dropout_count; }
  uint64_t totalDropoutMs() const { return _total_dropout_ms; }
  uint64_t maxDropoutMs() const { return _max_dropout_ms; }

 private:
  std::unordered_map<uint16_t, uint64_t> _sample_counts;
  uint64_t _dropout_count{0};
  uint64_t _total_dropout_ms{0};
  uint64_t _max_dropout_ms{0};
};

struct QualityPolicy {
  std::optional<uint64_t> max_dropout_ms;
  std::optional<uint64_t> min_samples;
  std::string topic;
  std::optional<int> instance;
  bool json = false;
};

std::optional<QualityPolicy> parseQualityPolicy(int argc, char** argv)
{
  QualityPolicy policy;
  for (int i = 3; i < argc;) {
    const std::string_view option = argv[i++];
    if (option == "--json" && !policy.json) {
      policy.json = true;
      continue;
    }
    if (option == "--min-samples") {
      if (i == argc || argv[i][0] == '\0') {
        return std::nullopt;
      }
      policy.topic = argv[i++];
    }
    if (i == argc) {
      return std::nullopt;
    }
    const std::string_view text = argv[i++];
    const auto end = text.data() + text.size();
    uint64_t number = 0;
    const auto parsed = std::from_chars(text.data(), end, number);
    if (parsed.ec != std::errc{} || parsed.ptr != end) {
      return std::nullopt;
    }
    if (option == "--max-dropout-ms" && !policy.max_dropout_ms) {
      policy.max_dropout_ms = number;
    } else if (option == "--min-samples" && !policy.min_samples) {
      policy.min_samples = number;
    } else if (option == "--instance" && !policy.instance &&
               number <= std::numeric_limits<uint8_t>::max()) {
      policy.instance = static_cast<int>(number);
    } else {
      return std::nullopt;
    }
  }
  if ((!policy.max_dropout_ms && !policy.min_samples) || (policy.instance && !policy.min_samples)) {
    return std::nullopt;
  }
  return policy;
}

void printDropouts(uint64_t count, uint64_t duration_ms)
{
  printf("Dropouts: %" PRIu64 ", total duration: %" PRIu64 " ms\n", count, duration_ms);
}

uint64_t topicSampleCount(const flight_log::Subscription& subscription, const SummaryData* summary)
{
  return summary ? summary->sampleCount(subscription.getAddLoggedMessage().msgId())
                 : subscription.size();
}

void printTopicCounts(flight_log::DataContainer& data, const SummaryData* summary = nullptr)
{
  printf("\nName (multi id)  - number of data points\n");
  for (const auto& item : data.subscriptionsByNameAndMultiId()) {
    const auto& subscription = *item.second;
    const auto count = topicSampleCount(subscription, summary);
    printf(" %s (%i)   -  %" PRIu64 "\n", item.first.name.c_str(), item.first.multi_id, count);
  }
}

uint64_t totalDropoutDuration(const flight_log::DataContainer& data)
{
  const auto& dropouts = data.dropouts();
  return std::accumulate(
      dropouts.begin(), dropouts.end(), uint64_t{0},
      [](uint64_t sum, const flight_log::Dropout& dropout) { return sum + dropout.durationMs(); });
}

size_t utf8SequenceLength(std::string_view text)
{
  const auto lead = static_cast<unsigned char>(text.front());
  if (lead < 0xc2 || lead > 0xf4) {
    return 0;
  }
  size_t length = 2;
  if (lead >= 0xf0) {
    length = 4;
  } else if (lead >= 0xe0) {
    length = 3;
  }
  if (text.size() < length) {
    return 0;
  }
  const auto second = static_cast<unsigned char>(text[1]);
  if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second > 0x9f) ||
      (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second > 0x8f)) {
    return 0;
  }
  for (size_t i = 1; i < length; ++i) {
    const auto continuation = static_cast<unsigned char>(text[i]);
    if (continuation < 0x80 || continuation > 0xbf) {
      return 0;
    }
  }
  return length;
}

void writeJsonString(std::ostream& output, std::string_view text)
{
  constexpr char hex[] = "0123456789abcdef";
  output.put('"');
  while (!text.empty()) {
    const auto first = static_cast<unsigned char>(text.front());
    size_t length = 1;
    if (first < 0x20) {
      output << "\\u00" << hex[first >> 4] << hex[first & 0xf];
    } else if (first == '"' || first == '\\') {
      output.put('\\').put(text.front());
    } else if (first < 0x80) {
      output.put(text.front());
    } else {
      const auto sequence = utf8SequenceLength(text);
      if (sequence == 0) {
        output << "\\ufffd";
      } else {
        length = sequence;
        output << text.substr(0, length);
      }
    }
    text.remove_prefix(length);
  }
  output.put('"');
}

void writeJsonReport(std::ostream& output, flight_log::DataContainer* data,
                     std::string_view input_error = {}, const SummaryData* summary = nullptr)
{
  const bool failed = data == nullptr || data->hadFatalError();
  const char* status = "error";
  if (!failed) {
    status = data->parsingErrors().empty() ? "ok" : "warning";
  }
  output << "{\"schema_version\":1,\"status\":\"" << status << "\",\"diagnostics\":[";
  if (data == nullptr) {
    writeJsonString(output, input_error);
  } else {
    const auto& errors = data->parsingErrors();
    for (size_t i = 0; i < errors.size(); ++i) {
      if (i != 0) {
        output.put(',');
      }
      writeJsonString(output, errors[i]);
    }
  }
  if (failed) {
    output << "],\"dropouts\":null,\"topics\":[]}\n";
    return;
  }

  const auto dropouts = summary ? summary->dropoutCount() : data->dropouts().size();
  const auto duration = summary ? summary->totalDropoutMs() : totalDropoutDuration(*data);
  output << "],\"dropouts\":{\"count\":" << dropouts
         << ",\"total_duration_ms\":" << duration << "},\"topics\":[";
  bool first_topic = true;
  for (const auto& [key, subscription] : data->subscriptionsByNameAndMultiId()) {
    if (!first_topic) {
      output.put(',');
    }
    first_topic = false;
    output << "{\"name\":";
    writeJsonString(output, key.name);
    output << ",\"instance\":" << key.multi_id
           << ",\"samples\":" << topicSampleCount(*subscription, summary) << '}';
  }
  output << "]}\n";
}

int reportInputError(const char* description, const char* path, bool json)
{
  if (json) {
    writeJsonReport(std::cout, nullptr, description);
  } else {
    std::fprintf(stderr, "%s '%s'\n", description, path);
  }
  return 1;
}

int finishReport(int status, const char* subject, const char* description)
{
  if (std::fflush(stdout) != 0 || std::ferror(stdout)) {
    std::fprintf(stderr, "%s: Cannot write %s\n", subject, description);
    return 1;
  }
  return status;
}

using StorageConfig = flight_log::DataContainer::StorageConfig;

class DropoutExportData final : public flight_log::DataContainer {
 public:
  DropoutExportData() : DataContainer(StorageConfig::Header) {}

  void dropout(const flight_log::Dropout& item) override { _durations_ms.push_back(item.durationMs()); }

  const std::vector<uint16_t>& durationsMs() const { return _durations_ms; }

 private:
  std::vector<uint16_t> _durations_ms;
};

class ParameterUpdateContainer final : public flight_log::DataContainer {
 public:
  ParameterUpdateContainer() : DataContainer(StorageConfig::Header) {}

  void parameter(const flight_log::Parameter& parameter) override
  {
    if (!isHeaderComplete()) {
      DataContainer::parameter(parameter);
      return;
    }
    auto update = parameter;
    update.field().resolveDefinition(messageFormats(), 0);
    changedParametersRef().push_back(std::move(update));
  }
};

std::shared_ptr<flight_log::DataContainer> readLog(
    const char* path, const std::shared_ptr<flight_log::DataContainer>& data_container, bool json)
{
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    reportInputError("Cannot open log", path, json);
    return nullptr;
  }
  std::array<uint8_t, 4096> buffer{};
  flight_log::Reader reader{data_container};
  do {
    file.read(reinterpret_cast<char*>(buffer.data()), buffer.size());
    if (file.bad() || (file.fail() && !file.eof())) {
      reportInputError("Cannot read log", path, json);
      return nullptr;
    }
    reader.readChunk(buffer.data(), static_cast<int>(file.gcount()));
    if (file.eof()) {
      reader.finish();
    }
  } while (file && !data_container->hadFatalError());

  if (json) {
    return data_container;
  }

  for (const auto& parsing_error : data_container->parsingErrors()) {
    std::fprintf(stderr, "%s: %s\n", path, parsing_error.c_str());
  }
  if (data_container->hadFatalError()) {
    return nullptr;
  }
  return data_container;
}

std::shared_ptr<flight_log::DataContainer> readLog(const char* path, StorageConfig storage,
                                                  bool json = false)
{
  return readLog(path, std::make_shared<flight_log::DataContainer>(storage), json);
}

int checkQuality(const char* path, const QualityPolicy& policy)
{
  const auto summary = std::make_shared<SummaryData>();
  if (!readLog(path, summary, false)) {
    return 1;
  }
  if (!summary->parsingErrors().empty()) {
    std::fprintf(stderr, "%s: Cannot check recording quality after a parsing warning\n", path);
    return 1;
  }

  const auto observed_dropout_ms = summary->maxDropoutMs();
  const bool dropout_passed =
      !policy.max_dropout_ms || observed_dropout_ms <= *policy.max_dropout_ms;
  const int instance = policy.instance.value_or(0);
  const auto& subscriptions = summary->subscriptionsByNameAndMultiId();
  const auto topic = policy.min_samples ? subscriptions.find({policy.topic, instance})
                                        : subscriptions.end();
  const bool topic_present = topic != subscriptions.end();
  const auto observed_samples =
      topic_present ? summary->sampleCount(topic->second->getAddLoggedMessage().msgId()) : 0;
  const bool samples_passed =
      !policy.min_samples || (topic_present && observed_samples >= *policy.min_samples);
  const bool passed = dropout_passed && samples_passed;

  if (policy.json) {
    auto& output = std::cout;
    output << std::boolalpha << "{\"schema_version\":1,\"passed\":" << passed << ",\"checks\":[";
    if (policy.max_dropout_ms) {
      output << "{\"kind\":\"max_dropout\",\"observed_ms\":" << observed_dropout_ms
             << ",\"limit_ms\":" << *policy.max_dropout_ms << ",\"passed\":" << dropout_passed
             << '}';
    }
    if (policy.min_samples) {
      if (policy.max_dropout_ms) {
        output.put(',');
      }
      output << "{\"kind\":\"min_samples\",\"topic\":";
      writeJsonString(output, policy.topic);
      output << ",\"instance\":" << instance << ",\"present\":" << topic_present
             << ",\"observed_samples\":" << observed_samples
             << ",\"minimum_samples\":" << *policy.min_samples << ",\"passed\":" << samples_passed
             << '}';
    }
    output << "]}\n";
    return passed ? 0 : 3;
  }

  if (policy.max_dropout_ms) {
    printf("%s maximum dropout %" PRIu64 " ms (limit %" PRIu64 " ms)\n",
           dropout_passed ? "PASS" : "FAIL", observed_dropout_ms, *policy.max_dropout_ms);
  }
  if (policy.min_samples) {
    if (!topic_present) {
      printf("FAIL topic %s (%d) missing (0 samples, minimum %" PRIu64 ")\n",
             policy.topic.c_str(), instance, *policy.min_samples);
    } else {
      printf("%s topic %s (%d) samples %" PRIu64 " (minimum %" PRIu64 ")\n",
             samples_passed ? "PASS" : "FAIL", policy.topic.c_str(), instance, observed_samples,
             *policy.min_samples);
    }
  }
  return passed ? 0 : 3;
}

template <typename T>
void writeParameterScalar(std::ostream& output, T value)
{
  if constexpr (std::is_floating_point_v<T>) {
    output << std::setprecision(std::numeric_limits<T>::max_digits10) << value;
  } else if constexpr (std::is_integral_v<T>) {
    output << flight_log::staticCastEnsureUnsignedChar<decltype(+value)>(value);
  } else {
    output << value;
  }
}

std::string describeParameter(const flight_log::Parameter& parameter)
{
  const auto& field = parameter.field();
  std::ostringstream description;
  description << field.type().name;
  if (field.arrayLength() >= 0) {
    description << '[' << field.arrayLength() << ']';
  }
  description << ' ';
  std::visit(
      [&description](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (flight_log::is_vector<T>::value) {
          description << '[';
          for (std::size_t i = 0; i < value.size(); ++i) {
            if (i != 0) {
              description << ", ";
            }
            writeParameterScalar(description, value[i]);
          }
          description << ']';
        } else {
          writeParameterScalar(description, value);
        }
      },
      parameter.value().asNativeTypeVariant());
  return description.str();
}

int compareParameters(const char* before_path, const char* after_path)
{
  const auto before_log = readLog(before_path, StorageConfig::Header);
  if (!before_log) {
    return 1;
  }
  const auto after_log = readLog(after_path, StorageConfig::Header);
  if (!after_log) {
    return 1;
  }

  const auto& before = before_log->initialParameters();
  const auto& after = after_log->initialParameters();
  auto old_param = before.begin();
  auto new_param = after.begin();
  bool changed = false;
  while (old_param != before.end() || new_param != after.end()) {
    if (new_param == after.end() ||
        (old_param != before.end() && old_param->first < new_param->first)) {
      printf("removed %s: %s\n", old_param->first.c_str(),
             describeParameter(old_param->second).c_str());
      ++old_param;
      changed = true;
    } else if (old_param == before.end() || new_param->first < old_param->first) {
      printf("added %s: %s\n", new_param->first.c_str(),
             describeParameter(new_param->second).c_str());
      ++new_param;
      changed = true;
    } else {
      const auto& old_value = old_param->second;
      const auto& new_value = new_param->second;
      const bool same_type = old_value.field() == new_value.field();
      if (!same_type || old_value.valueRaw() != new_value.valueRaw()) {
        printf("%s %s: %s -> %s\n", same_type ? "changed" : "type-changed",
               old_param->first.c_str(), describeParameter(old_value).c_str(),
               describeParameter(new_value).c_str());
        changed = true;
      }
      ++old_param;
      ++new_param;
    }
  }
  if (!changed) {
    std::puts("No initial parameter differences.");
  }
  return 0;
}

int exportDropouts(const char* path)
{
  const auto data = std::make_shared<DropoutExportData>();
  if (!readLog(path, data, false)) {
    return 1;
  }

  std::puts("dropout_index,duration_ms");
  const auto& durations = data->durationsMs();
  for (std::size_t i = 0; i < durations.size(); ++i) {
    std::printf("%zu,%u\n", i, static_cast<unsigned int>(durations[i]));
  }
  return 0;
}

int inspectLog(const char* path, bool json, bool summary_only, bool parameter_changes)
{
  const auto summary = summary_only ? std::make_shared<SummaryData>() : nullptr;
  std::shared_ptr<flight_log::DataContainer> data_container;
  if (summary) {
    data_container = readLog(path, summary, json);
  } else if (parameter_changes) {
    data_container = readLog(path, std::make_shared<ParameterUpdateContainer>(), false);
  } else {
    data_container = readLog(path, StorageConfig::FullLog, json);
  }
  if (!data_container) {
    return 1;
  }
  if (json) {
    writeJsonReport(std::cout, data_container.get(), {}, summary.get());
    return data_container->hadFatalError() ? 1 : 0;
  }

  if (summary) {
    printDropouts(summary->dropoutCount(), summary->totalDropoutMs());
    printTopicCounts(*summary, summary.get());
    return 0;
  }

  auto print_value = [](const std::string& name, const flight_log::Value& value) {
    std::visit(
        [&name](auto&& arg) {
          using T = std::decay_t<decltype(arg)>;
          if constexpr (std::is_same_v<T, std::string>) {
            printf(" %s: %s\n", name.c_str(), arg.c_str());
          } else if constexpr (std::is_same_v<T, bool>) {
            printf(" %s: %s\n", name.c_str(), arg ? "true" : "false");
          } else if constexpr (std::is_same_v<T, char>) {
            printf(" %s: %u\n", name.c_str(),
                   static_cast<unsigned int>(static_cast<unsigned char>(arg)));
          } else if constexpr (std::is_integral_v<T> && std::is_signed_v<T>) {
            printf(" %s: %" PRId64 "\n", name.c_str(), static_cast<int64_t>(arg));
          } else if constexpr (std::is_integral_v<T>) {
            printf(" %s: %" PRIu64 "\n", name.c_str(), static_cast<uint64_t>(arg));
          } else if constexpr (std::is_same_v<T, double>) {
            printf(" %s: %.*g\n", name.c_str(), std::numeric_limits<double>::max_digits10, arg);
          } else if constexpr (std::is_same_v<T, float>) {
            printf(" %s: %.*g\n", name.c_str(), std::numeric_limits<float>::max_digits10,
                   static_cast<double>(arg));
          } else {
            printf(" %s: <data>\n", name.c_str());
          }
        },
        value.asNativeTypeVariant());
  };

  if (parameter_changes) {
    const auto& updates = data_container->changedParameters();
    printf("Parameter updates: %zu\n", updates.size());
    for (const auto& update : updates) {
      print_value(update.field().name(), update.value());
    }
    return 0;
  }

  // Dropouts
  printf("Dropouts: %zu, total duration: %" PRIu64 " ms\n", data_container->dropouts().size(),
         totalDropoutDuration(*data_container));

  // Info messages
  printf("Info Messages:\n");
  for (const auto& info_msg : data_container->messageInfo()) {
    print_value(info_msg.second.field().name(), info_msg.second.value());
  }
  // Info multi messages
  printf("Info Multiple Messages:");
  for (const auto& info_msg : data_container->messageInfoMulti()) {
    printf(" [%s: %zu],", info_msg.first.c_str(), info_msg.second.size());
  }
  printf("\n");

  printTopicCounts(*data_container);

  printf("Formats:\n");
  for (const auto& msg_format : data_container->messageFormats()) {
    std::string format_fields;
    for (const auto& field : msg_format.second->fields()) {
      format_fields += field->encode() + ", ";
    }
    printf(" %s: %s\n", msg_format.second->name().c_str(), format_fields.c_str());
  }

  // logging
  printf("Logging:\n");
  for (const auto& logging : data_container->logging()) {
    std::string tag_str;
    if (logging.hasTag()) {
      tag_str = std::to_string(logging.tag()) + " ";
    }
    printf(" %s<%s> %" PRIu64 " %s\n", tag_str.c_str(), logging.logLevelStr().c_str(),
           logging.timestamp(), logging.message().c_str());
  }

  // Parameters
  printf("Default Params:\n");
  using DefaultType = flight_log::ulog_parameter_default_type_t;
  for (const auto& [type, parameters] : data_container->defaultParametersByType()) {
    switch (type) {
      case DefaultType::system:
        printf(" [system]\n");
        break;
      case DefaultType::current_setup:
        printf(" [current setup]\n");
        break;
      default:
        printf(" [category %u]\n", static_cast<unsigned int>(type));
        break;
    }
    for (const auto& [name, parameter] : parameters) {
      print_value(name, parameter.value());
    }
  }
  printf("Initial Params:\n");
  for (const auto& initial_param : data_container->initialParameters()) {
    print_value(initial_param.second.field().name(), initial_param.second.value());
  }

  return 0;
}

using FieldReader = std::function<flight_log::Value(const flight_log::TypedDataView&)>;

struct CsvColumn {
  std::string name;
  FieldReader read;
};

void addCsvColumns(const flight_log::MessageFormat& format, const std::string& prefix,
                   const FieldReader& parent, std::vector<CsvColumn>& columns)
{
  using FieldType = flight_log::Field::BasicType;
  for (const auto& field : format.fields()) {
    if (field->name().rfind("_padding", 0) == 0) {
      continue;
    }
    const auto type = field->type().type;
    const bool expand_array = field->arrayLength() >= 0 && type != FieldType::CHAR;
    const int count = expand_array ? field->arrayLength() : 1;
    for (int i = 0; i < count; ++i) {
      auto name = prefix + field->name();
      if (expand_array) {
        name += '[' + std::to_string(i) + ']';
      }
      const auto read = [parent, field, expand_array, i](const flight_log::TypedDataView& sample) {
        const auto value = parent ? parent(sample)[field] : sample[field];
        return expand_array ? value[static_cast<std::size_t>(i)] : value;
      };
      if (type == FieldType::NESTED) {
        addCsvColumns(*field->nestedFormat(), name + '.', read, columns);
      } else {
        columns.push_back({std::move(name), read});
      }
    }
  }
}

void writeCsvText(std::ostream& output, std::string_view text)
{
  if (text.find_first_of(",\"\r\n") == std::string_view::npos) {
    output << text;
    return;
  }
  output << '"';
  for (const char character : text) {
    if (character == '"') {
      output << '"';
    }
    output << character;
  }
  output << '"';
}

void writeCsvValue(std::ostream& output, const flight_log::Value& value)
{
  std::visit(
      [&output](const auto& native) {
        using T = std::decay_t<decltype(native)>;
        if constexpr (std::is_floating_point_v<T>) {
          output << std::setprecision(std::numeric_limits<T>::max_digits10) << native;
        } else if constexpr (std::is_integral_v<T>) {
          output << flight_log::staticCastEnsureUnsignedChar<decltype(+native)>(native);
        } else if constexpr (std::is_same_v<T, std::string>) {
          writeCsvText(output, native);
        } else {
          throw flight_log::AccessException("Expected a scalar CSV column");
        }
      },
      value.asNativeTypeVariant());
}

struct ExportOptions {
  int instance = 0;
  uint64_t start_us = 0;
  uint64_t end_us = std::numeric_limits<uint64_t>::max();
  std::vector<std::string> columns;
};

bool parseExportOptions(int argc, char** argv, ExportOptions& options)
{
  for (int i = 4; i < argc; i += 2) {
    const std::string_view option = argv[i];
    const std::string_view text = argv[i + 1];
    if (option == "--column") {
      if (text.empty()) {
        std::fputs("--column requires a name\n", stderr);
        return false;
      }
      options.columns.emplace_back(text);
      continue;
    }
    uint64_t number = 0;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, number);
    if (parsed.ec != std::errc{} || parsed.ptr != end) {
      std::fprintf(stderr, "Invalid number for %s: %s\n", argv[i], argv[i + 1]);
      return false;
    }
    if (option == "--start-us") {
      options.start_us = number;
    } else if (option == "--end-us") {
      options.end_us = number;
    } else if (option == "--instance" && number <= std::numeric_limits<uint8_t>::max()) {
      options.instance = static_cast<int>(number);
    } else {
      std::fprintf(stderr, "Invalid export option or value: %s %s\n", argv[i], argv[i + 1]);
      return false;
    }
  }
  if (options.start_us > options.end_us) {
    std::fputs("--start-us must be less than or equal to --end-us\n", stderr);
    return false;
  }
  return true;
}

int exportTopic(const char* path, const char* topic, const ExportOptions& options)
{
  const auto data = readLog(path, StorageConfig::FullLog);
  if (!data) {
    return 1;
  }
  const auto& subscriptions = data->subscriptionsByNameAndMultiId();
  const auto selected = subscriptions.find({topic, options.instance});
  if (selected == subscriptions.end()) {
    std::fprintf(stderr, "%s: Topic '%s' instance %d not found\n", path, topic, options.instance);
    return 1;
  }
  const auto& subscription = *selected->second;
  const auto& fields = subscription.fieldMap();
  const auto timestamp = fields.find("timestamp");
  if (timestamp == fields.end() || timestamp->second->arrayLength() >= 0 ||
      timestamp->second->type().type != flight_log::Field::BasicType::UINT64) {
    std::fprintf(stderr, "%s: Topic '%s' has no scalar uint64_t timestamp\n", path, topic);
    return 1;
  }

  std::vector<CsvColumn> columns;
  addCsvColumns(*subscription.format(), "", {}, columns);
  if (!options.columns.empty()) {
    std::vector<CsvColumn> selected_columns;
    selected_columns.reserve(options.columns.size());
    for (const auto& name : options.columns) {
      const auto column =
          std::find_if(columns.begin(), columns.end(),
                       [&name](const CsvColumn& item) { return item.name == name; });
      if (column == columns.end()) {
        std::fprintf(stderr, "%s: Column '%s' not found in topic '%s' instance %d\n", path,
                     name.c_str(), topic, options.instance);
        return 1;
      }
      selected_columns.push_back(*column);
    }
    columns = std::move(selected_columns);
  }
  for (std::size_t i = 0; i < columns.size(); ++i) {
    if (i != 0) {
      std::cout << ',';
    }
    writeCsvText(std::cout, columns[i].name);
  }
  std::cout << '\n';
  for (const auto sample : subscription) {
    const auto time_us = sample[timestamp->second].as<uint64_t>();
    if (time_us < options.start_us || time_us > options.end_us) {
      continue;
    }
    for (std::size_t i = 0; i < columns.size(); ++i) {
      if (i != 0) {
        std::cout << ',';
      }
      writeCsvValue(std::cout, columns[i].read(sample));
    }
    std::cout << '\n';
  }
  if (!std::cout.flush()) {
    std::fputs("Cannot write topic CSV\n", stderr);
    return 1;
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv)
{
  constexpr auto usage = "Usage: flight-log-inspector [--json] [--summary-only] <file.ulg>\n"
                         "       flight-log-inspector export-dropouts <file.ulg>\n"
                         "       flight-log-inspector --parameter-changes <file.ulg>\n"
                         "       flight-log-inspector export-topic <file.ulg> <topic>\n"
                         "         [--instance N] [--start-us N] [--end-us N] [--column NAME]...\n"
                         "       flight-log-inspector diff-params <before.ulg> <after.ulg>\n"
                         "       flight-log-inspector check <file.ulg> [--json] [--max-dropout-ms N]\n"
                         "         [--min-samples TOPIC N [--instance N]]\n";
  const std::string_view first = argc > 1 ? argv[1] : "";
  if (argc == 2 && first == "--help") {
    std::fputs(usage, stdout);
    return finishReport(0, "flight-log-inspector", "help text");
  }
  if (first == "check") {
    if (argc < 3) {
      std::fputs(usage, stderr);
      return 2;
    }
    try {
      const auto policy = parseQualityPolicy(argc, argv);
      if (!policy) {
        std::fputs(usage, stderr);
        return 2;
      }
      return finishReport(checkQuality(argv[2], *policy), argv[2], "quality report");
    } catch (const std::exception& error) {
      std::fprintf(stderr, "%s: %s\n", argv[2], error.what());
      return 1;
    }
  }
  if (first == "diff-params") {
    if (argc != 4) {
      std::fputs(usage, stderr);
      return 2;
    }
    try {
      return finishReport(compareParameters(argv[2], argv[3]), "diff-params", "parameter diff");
    } catch (const std::exception& error) {
      std::fprintf(stderr, "diff-params: %s\n", error.what());
      return 1;
    }
  }
  if (first == "export-topic") {
    if (argc < 4 || (argc - 4) % 2 != 0) {
      std::fputs(usage, stderr);
      return 2;
    }
    ExportOptions options;
    if (!parseExportOptions(argc, argv, options)) {
      return 2;
    }
    try {
      return exportTopic(argv[2], argv[3], options);
    } catch (const std::exception& error) {
      std::fprintf(stderr, "%s: %s\n", argv[2], error.what());
      return 1;
    }
  }
  const std::string_view second = argc > 2 ? argv[2] : "";
  const bool json_summary = (first == "--json" && second == "--summary-only") ||
                            (first == "--summary-only" && second == "--json");
  const bool json = json_summary || first == "--json";
  const bool summary_only = json_summary || first == "--summary-only";
  const bool parameter_changes = first == "--parameter-changes";
  const bool export_dropouts = first == "export-dropouts";
  const bool has_mode = json || parameter_changes || summary_only || export_dropouts;
  const int path_index = json_summary ? 3 : (has_mode ? 2 : 1);
  if (argc != path_index + 1) {
    std::fputs(usage, stderr);
    return 2;
  }
  const char* path = argv[path_index];
  try {
    if (export_dropouts) {
      return finishReport(exportDropouts(path), path, "dropout CSV");
    }
    return finishReport(inspectLog(path, json, summary_only, parameter_changes), path,
                        parameter_changes ? "parameter updates" : "log report");
  } catch (const std::exception& error) {
    if (json) {
      writeJsonReport(std::cout, nullptr, error.what());
    } else {
      std::fprintf(stderr, "%s: %s\n", path, error.what());
    }
    return 1;
  }
}
