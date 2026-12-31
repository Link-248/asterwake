// A module the game loads later (NRO): it uses the program's and the sdk's names, and gives main two it had bound to nothing
int sdk_add(int, int), both(void);
extern int sdk_counter;
int plugin_numbers[4] = {10, 20, 30, 40};
static int *second = &plugin_numbers[1];                 // an address with an addend
int *volatile plugin_counter = &sdk_counter;
static volatile int g_inits, g_zero[0x1800];
__attribute__((constructor)) static void init(void) { g_inits++; g_zero[0x17FF]++; }
int plugin_add(int a) { *second += a; return sdk_add(*second, both()) - *plugin_counter + 1000 * g_inits + 10000 * g_zero[0x17FF]; }
__attribute__((visibility("hidden"))) extern void (*__init_start[])(void), (*__init_end[])(void);
void _init(void) { for (void (**f)(void) = __init_start; f < __init_end; f++) (*f)(); }
void _fini(void) { sdk_counter += 100; }
