/**
 * @file awk_fields.cpp
 * @brief awk records and fields: field splitting, $N access and $0 reconstruction.
 */

#include <string>
#include <string_view>
#include <vector>

#include "awk_interp.h"

namespace wbsh {

	namespace awk_detail {

		// A single space as FS is special in awk: fields are split on runs
		// of blanks and newlines, and leading/trailing ones are ignored.
		static bool isWhitespaceSeparator(const std::string& separator) {
			return separator == " ";
		}

		static bool isFieldBlank(char c) {
			return c == ' ' || c == '\t' || c == '\n';
		}

		static void splitOnBlanks(std::string_view text, TextParts& parts) {
			const std::size_t size = text.size();
			std::size_t i = 0;
			while (i < size) {
				while (i < size && isFieldBlank(text[i])) ++i;
				if (i >= size) break;

				const std::size_t start = i;
				while (i < size && !isFieldBlank(text[i])) ++i;
				parts.push_back(text.substr(start, i - start));
			}
		}

		static void splitOnChar(std::string_view text, char separator, TextParts& parts) {
			std::size_t end = text.find(separator);
			for (; end != std::string_view::npos; end = text.find(separator)) {
				parts.push_back(text.substr(0, end));
				text.remove_prefix(end + 1);
			}

			parts.push_back(text);
		}

		void splitByRegex(const std::string& text, const AwkRegex& re, TextParts& parts) {
			const std::string_view view = text;
			std::size_t pos = 0;
			std::size_t found = 0;
			std::size_t length = 0;
			while (awkRegexFind(re, text, pos, found, length)) {
				// A zero-width separator would re-match in place forever; stop and
				// let the tail below become the final field.
				if (length == 0) break;

				parts.push_back(view.substr(pos, found - pos));
				pos = found + length;
			}

			parts.push_back(view.substr(pos));
		}

		static void splitIntoCharacters(std::string_view text, TextParts& parts) {
			for (std::size_t i = 0; i < text.size(); ++i) parts.push_back(text.substr(i, 1));
		}

		void Interpreter::splitWithSeparator(const std::string& text, const std::string& separator,
				TextParts& parts) {
			if (text.empty()) return;

			if (isWhitespaceSeparator(separator)) {
				splitOnBlanks(text, parts);
			} else if (separator.empty()) {
				splitIntoCharacters(text, parts);
			} else if (separator.size() == 1) {
				splitOnChar(text, separator[0], parts);
			} else {
				const std::shared_ptr<const AwkRegex> re = dynamicRegex(separator);
				if (re->ok) splitByRegex(text, *re, parts);
				else        parts.push_back(text);
			}
		}

		const AwkRegex* Interpreter::separatorRegex(SeparatorRegex& cache,
				const std::string& pattern) {
			if (!cache.regex || cache.pattern != pattern) {
				cache.pattern = pattern;
				cache.regex = regex_cache.get(pattern);
			}

			return cache.regex->ok ? cache.regex.get() : nullptr;
		}

		static std::string bracketEscaped(char c) {
			const std::string text(1, c);
			if (c == '\\' || c == ']' || c == '[' || c == '^' || c == '-') return "\\" + text;
			return text;
		}

		// With RS = "" a newline separates fields whatever FS is.
		std::string Interpreter::paragraphFieldPattern() const {
			if (FS.size() == 1) return "[" + bracketEscaped(FS[0]) + "\\n]";
			return "(?:" + FS + ")|\\n";
		}

		void Interpreter::findRecordParts(TextParts& parts) {
			if (record.empty()) return;

			if (isWhitespaceSeparator(FS)) {
				splitOnBlanks(record, parts);
				return;
			}

			if (FS.size() == 1 && !RS.empty()) {
				splitOnChar(record, FS[0], parts);
				return;
			}

			const std::string pattern = RS.empty() ? paragraphFieldPattern() : FS;
			const AwkRegex* re = separatorRegex(fs_regex, pattern);
			if (re != nullptr) splitByRegex(record, *re, parts);
			else               parts.push_back(record);
		}

		// The fields of the last record keep their memory for this one's.
		void Interpreter::splitRecord() {
			record_parts.clear();
			findRecordParts(record_parts);
			fields.resize(record_parts.size());
			for (std::size_t i = 0; i < fields.size(); ++i) fields[i].setPending(record_parts[i]);
			fields_split = true;
		}

		void Interpreter::ensureFields() {
			if (!fields_split) splitRecord();
		}

		void Interpreter::setRecord(std::string text) {
			record = std::move(text);
			fields_split = false;
		}

		void Interpreter::rebuildRecord() {
			record.clear();
			for (std::size_t i = 0; i < fields.size(); ++i) {
				if (i != 0) record += OFS;
				record += text(fields[i]);
			}
		}

		AwkValue Interpreter::getField(int index) {
			if (index == 0) return AwkValue::input(record);
			if (index < 0) return AwkValue::str("");

			ensureFields();
			if (static_cast<std::size_t>(index) > fields.size()) return AwkValue::str("");

			AwkValue& field = fields[static_cast<std::size_t>(index) - 1];
			field.resolvePending();
			return field;
		}

		void Interpreter::growFields(std::size_t count) {
			if (count > fields.size()) fields.resize(count, AwkValue::str(""));
		}

		void Interpreter::setField(int index, AwkValue value) {
			if (index == 0) {
				setRecord(text(value));
				return;
			}

			if (index < 0) return;

			ensureFields();
			const auto slot = static_cast<std::size_t>(index);
			growFields(slot);
			fields[slot - 1] = std::move(value);
			rebuildRecord();
		}

		void Interpreter::setFieldCount(int count) {
			if (count < 0) count = 0;
			ensureFields();
			fields.resize(static_cast<std::size_t>(count), AwkValue::str(""));
			rebuildRecord();
		}

	}  // namespace awk_detail

}  // namespace wbsh
