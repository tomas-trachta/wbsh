/**
 * @file selftest_kitty.cpp
 * @brief Checks for the kitty keyboard protocol: the flags and the key encoding.
 */

#include "selftest_internal.h"

#include "kitty_keys.h"
#include "screen.h"

#include <windows.h>

#include <string>

namespace wbshterm {

	namespace kitty_test {

		using test::Report;
		using test::feedToScreen;

		static const unsigned int kEveryKey = kKittyDisambiguate | kKittyEventTypes | kKittyAllKeys;

		class CollectingResponder : public VtResponder {
		public:
			void vtRespond(const std::string& bytes) override { replies += bytes; }

			std::string replies;
		};

		static KittyKey letterA() {
			KittyKey key;
			key.press.virtual_key = 'A';
			key.scan_code         = 0x1E;
			key.plain             = U'a';
			key.shifted           = U'A';
			key.text              = U"a";
			return key;
		}

		static KittyKey keyOf(unsigned int virtual_key, const std::u32string& text) {
			KittyKey key;
			key.press.virtual_key = virtual_key;
			key.text              = text;
			return key;
		}

		static KittyKey arrowUp() {
			KittyKey key = keyOf(VK_UP, U"");
			key.enhanced = true;
			return key;
		}

		static KittyKey released(KittyKey key) {
			key.action = KeyAction::Release;
			key.text.clear();
			return key;
		}

		static void expect(Report& report, const char* what, const KittyKey& key,
				unsigned int flags, const std::string& wanted) {
			const std::string bytes = encodeKittyKey(key, flags, KeyModes());
			report.check(what, bytes == wanted, bytes);
		}

		static void checkTextStaysText(Report& report) {
			expect(report, "a letter is still typed as itself", letterA(), kKittyDisambiguate, "a");

			KittyKey capital = letterA();
			capital.press.shift = true;
			capital.text        = U"A";
			expect(report, "and so is its capital", capital, kKittyDisambiguate, "A");

			KittyKey czech = letterA();
			czech.press.virtual_key = '2';
			czech.scan_code         = 0x03;
			czech.plain             = 0x011B;
			czech.shifted           = U'2';
			czech.text              = std::u32string(1, 0x011B);
			expect(report, "a Czech letter goes out as UTF-8", czech, kKittyDisambiguate,
				"\xc4\x9b");

			KittyKey digit = keyOf(VK_NUMPAD1, U"1");
			digit.plain = U'1';
			expect(report, "a keypad digit with Num Lock on is text", digit, kKittyDisambiguate,
				"1");
			expect(report, "a dead key alone sends nothing", keyOf(VK_OEM_PLUS, U""),
				kKittyDisambiguate, "");
		}

		static void checkDisambiguatedKeys(Report& report) {
			KittyKey control = letterA();
			control.press.control = true;
			control.text          = U"\x01";
			expect(report, "Ctrl+A is an escape code", control, kKittyDisambiguate, "\x1b[97;5u");

			control.press.shift = true;
			expect(report, "Ctrl+Shift+A keeps the unshifted letter", control, kKittyDisambiguate,
				"\x1b[97;6u");

			KittyKey alt = letterA();
			alt.press.alt = true;
			expect(report, "Alt+A no longer looks like Escape and a", alt, kKittyDisambiguate,
				"\x1b[97;3u");
			expect(report, "Escape has a code of its own", keyOf(VK_ESCAPE, U"\x1b"),
				kKittyDisambiguate, "\x1b[27u");
		}

		static void checkEnterTabBackspace(Report& report) {
			KittyKey enter = keyOf(VK_RETURN, U"\r");
			expect(report, "plain Enter stays a carriage return", enter, kKittyDisambiguate, "\r");
			expect(report, "plain Backspace stays DEL", keyOf(VK_BACK, U"\b"), kKittyDisambiguate,
				"\x7f");

			enter.press.shift = true;
			enter.num_lock    = true;
			expect(report, "Shift+Enter is told apart, whatever Num Lock says", enter,
				kKittyDisambiguate, "\x1b[13;2u");

			const KittyKey up = released(keyOf(VK_RETURN, U""));
			expect(report, "Enter coming up is not reported beside text", up,
				kKittyDisambiguate | kKittyEventTypes, "");
			expect(report, "and is once every key is an escape code", up, kEveryKey,
				"\x1b[13;1:3u");
		}

		static void checkFunctionalKeys(Report& report) {
			expect(report, "Up without modifiers is short", arrowUp(), kKittyDisambiguate,
				"\x1b[A");

			KittyKey held = arrowUp();
			held.press.control = true;
			held.action        = KeyAction::Repeat;
			expect(report, "a held Ctrl+Up says it repeats", held,
				kKittyDisambiguate | kKittyEventTypes, "\x1b[1;5:2A");
			expect(report, "but only to a program that asked", held, kKittyDisambiguate,
				"\x1b[1;5A");

			KittyKey keypad = arrowUp();
			keypad.enhanced = false;
			expect(report, "the keypad's Up is another key", keypad, kKittyDisambiguate,
				"\x1b[57419u");
			expect(report, "F3 avoids the cursor report's letter", keyOf(VK_F3, U""),
				kKittyDisambiguate, "\x1b[13~");
			expect(report, "F13 has a code", keyOf(VK_F13, U""), kKittyDisambiguate,
				"\x1b[57376u");
			expect(report, "F5 coming up is reported", released(keyOf(VK_F5, U"")),
				kKittyDisambiguate | kKittyEventTypes, "\x1b[15;1:3~");
		}

		static void checkCursorModeWithoutDisambiguation(Report& report) {
			KeyModes modes;
			modes.application_cursor = true;
			const std::string legacy = encodeKittyKey(arrowUp(), kKittyAlternateKeys, modes);
			const std::string kitty = encodeKittyKey(arrowUp(), kKittyDisambiguate, modes);
			report.check("application cursor keys end where the protocol begins",
				legacy == "\x1bOA" && kitty == "\x1b[A", legacy + kitty);
		}

		static void checkEveryKeyReported(Report& report) {
			expect(report, "a letter becomes an escape code", letterA(), kEveryKey, "\x1b[97u");
			expect(report, "and reports coming up", released(letterA()), kEveryKey,
				"\x1b[97;1:3u");

			KittyKey locked = letterA();
			locked.caps_lock = true;
			locked.num_lock  = true;
			expect(report, "the locks are reported with it", locked, kEveryKey, "\x1b[97;193u");

			KittyKey shift = keyOf(VK_SHIFT, U"");
			shift.press.shift = true;
			shift.scan_code   = 0x36;
			expect(report, "the right Shift is a key", shift, kEveryKey, "\x1b[57447;2u");
			expect(report, "unless text is still text", shift, kKittyDisambiguate, "");

			shift.action = KeyAction::Repeat;
			expect(report, "a held Shift does not repeat", shift, kEveryKey, "");
		}

		static void checkAlternatesAndText(Report& report) {
			KittyKey capital = letterA();
			capital.press.shift = true;
			capital.text        = U"A";
			expect(report, "the shifted key and the text ride along", capital,
				kKittyEveryFlag, "\x1b[97:65;2;65u");

			KittyKey cyrillic = letterA();
			cyrillic.press.control = true;
			cyrillic.scan_code     = 0x2E;
			cyrillic.plain         = 0x0441;
			cyrillic.text.clear();
			expect(report, "a Cyrillic layout names the US key too", cyrillic,
				kKittyDisambiguate | kKittyAlternateKeys, "\x1b[1089::99;5u");

			expect(report, "text without modifiers leaves their field empty", letterA(),
				kKittyEveryFlag, "\x1b[97;;97u");

			KittyKey alt = letterA();
			alt.press.alt = true;
			expect(report, "Alt+A types no text", alt, kKittyEveryFlag, "\x1b[97;3u");
			expect(report, "a control character is not text", keyOf(VK_RETURN, U"\r"),
				kKittyEveryFlag, "\x1b[13u");
		}

		static void checkFlagStack(Report& report) {
			Screen screen(10, 2);
			CollectingResponder responder;
			screen.setResponder(&responder);
			screen.setKittyKeyboard(true);

			feedToScreen(screen, "\x1b[?u\x1b[>1u\x1b[>5u\x1b[?u\x1b[<u\x1b[?u\x1b[<9u\x1b[?u");
			report.check("flags are pushed, popped and asked for",
				responder.replies == "\x1b[?0u\x1b[?5u\x1b[?1u\x1b[?0u", responder.replies);

			responder.replies.clear();
			feedToScreen(screen, "\x1b[=3u\x1b[?u\x1b[=4;2u\x1b[?u");
			feedToScreen(screen, "\x1b[=2;3u\x1b[?u\x1b[=255u\x1b[?u");
			report.check("and set, added to and taken from",
				responder.replies == "\x1b[?3u\x1b[?7u\x1b[?5u\x1b[?31u", responder.replies);

			for (int i = 0; i < 1000; ++i) feedToScreen(screen, "\x1b[>1u");
			feedToScreen(screen, "\x1b[<16u");
			report.check("a program that only pushes fills a bounded stack",
				screen.kittyFlags() == 0, std::to_string(screen.kittyFlags()));
		}

		static void checkFlagsEnd(Report& report) {
			Screen screen(10, 2);
			screen.setKittyKeyboard(true);

			feedToScreen(screen, "\x1b[>1u\x1b[?1049h");
			const bool fresh = screen.kittyFlags() == 0;
			feedToScreen(screen, "\x1b[>8u\x1b[?1049l");
			report.check("the alternate screen has flags of its own",
				fresh && screen.kittyFlags() == 1, std::to_string(screen.kittyFlags()));

			feedToScreen(screen, "\x1b[?1049h");
			report.check("which do not outlive it", screen.kittyFlags() == 0, "");

			feedToScreen(screen, "\x1b[?1049l\x1b" "c");
			report.check("RIS clears the flags", screen.kittyFlags() == 0, "");

			feedToScreen(screen, "\x1b[>1u\x1b]133;D;1\x07");
			report.check("a finished command takes its flags along", screen.kittyFlags() == 0, "");
		}

		static void checkOnlyWhereOffered(Report& report) {
			Screen screen(10, 2);
			CollectingResponder responder;
			screen.setResponder(&responder);

			feedToScreen(screen, "ab\x1b[>1u\x1b[?u");
			report.check("a console that drops the keys is not offered them",
				screen.kittyFlags() == 0 && responder.replies.empty(), responder.replies);

			feedToScreen(screen, "\x1b[s\x1b[H\x1b[u");
			report.check("CSI u alone still restores the cursor", screen.cursor().column == 2,
				std::to_string(screen.cursor().column));
		}

	} /* namespace kitty_test */

	void runKittyChecks(test::Report& report) {
		kitty_test::checkTextStaysText(report);
		kitty_test::checkDisambiguatedKeys(report);
		kitty_test::checkEnterTabBackspace(report);
		kitty_test::checkFunctionalKeys(report);
		kitty_test::checkCursorModeWithoutDisambiguation(report);
		kitty_test::checkEveryKeyReported(report);
		kitty_test::checkAlternatesAndText(report);
		kitty_test::checkFlagStack(report);
		kitty_test::checkFlagsEnd(report);
		kitty_test::checkOnlyWhereOffered(report);
	}

} /* namespace wbshterm */
