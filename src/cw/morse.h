// Morse code table + lookup. Header-only, no dependencies.
#pragma once
#include <cstring>

namespace cw {

struct MorseEntry { const char* code; char ch; };

inline const MorseEntry* morse_table(int& count) {
  static const MorseEntry kTable[] = {
    {".-",'A'},{"-...",'B'},{"-.-.",'C'},{"-..",'D'},{".",'E'},{"..-.",'F'},
    {"--.",'G'},{"....",'H'},{"..",'I'},{".---",'J'},{"-.-",'K'},{".-..",'L'},
    {"--",'M'},{"-.",'N'},{"---",'O'},{".--.",'P'},{"--.-",'Q'},{".-.",'R'},
    {"...",'S'},{"-",'T'},{"..-",'U'},{"...-",'V'},{".--",'W'},{"-..-",'X'},
    {"-.--",'Y'},{"--..",'Z'},
    {"-----",'0'},{".----",'1'},{"..---",'2'},{"...--",'3'},{"....-",'4'},
    {".....",'5'},{"-....",'6'},{"--...",'7'},{"---..",'8'},{"----.",'9'},
    {".-.-.-",'.'},{"--..--",','},{"..--..",'?'},{"-..-.",'/'},{"-...-",'='},
    {".-.-.",'+'},{"-....-",'-'},{"---...",':'},{".--.-.",'@'},{".----.",'\''},
  };
  count = sizeof(kTable) / sizeof(kTable[0]);
  return kTable;
}

// Decode a dot/dash string to a character; '*' for an unknown pattern.
inline char decode_morse(const char* code) {
  int n = 0;
  const MorseEntry* t = morse_table(n);
  for (int i = 0; i < n; ++i)
    if (std::strcmp(t[i].code, code) == 0) return t[i].ch;
  return '*';
}

} // namespace cw
