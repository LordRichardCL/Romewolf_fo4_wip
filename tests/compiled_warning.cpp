// The game's SaveGameWarning written again in C++, to see what Visual C++ makes of it. In a file of its own: in the game,
// too, the functions it calls are somewhere else, so the compiler can't know what they do.
#ifdef _MSC_VER
#include <cstdarg>

extern void* g_object;
void Channel(int channel, const char* format, va_list* values);
void AddNote(void* object, const char* format, va_list values);

void CompiledWarning(const char* format, ...)
{
    va_list values;
    va_start(values, format);
    Channel(6, format, &values);
    if (g_object)
        AddNote(g_object, format, values);
}
#endif
