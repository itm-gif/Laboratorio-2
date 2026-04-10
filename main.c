#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdint.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"


static const int ROW_PINS[8]  = {13, 12, 14, 27, 26, 25, 33, 32};
static const int COLR_PINS[8] = {23, 22, 21, 19, 18,  5, 17, 16};
static const int COLG_PINS[8] = {-1,  2, 15,  0,  1,  3,  4, -1};

#define BTN_LEFT   34 //izquierda
#define BTN_RIGHT  35 //derecha

//constantes
#define GRID_OFFSET  1 //empieza en 1, no en 0
#define GRID_SIZE    6 //6x6 zona de juego 
#define MAX_LEN     36 //longituf maxima
#define SPEED_INIT  400 //Vi
#define SPEED_DELTA  20 //V que aumenta
#define SPEED_MIN    100 //V min 

#define FRAME_MS     16 // ciclo multiplexeado

#define DIR_UP     0
#define DIR_RIGHT  1
#define DIR_DOWN   2
#define DIR_LEFT   3
// Girar a la derecha = (dirección + 1) % 4
// Girar a la izquierda = (dirección + 3) % 4  (equivale a -1 con módulo positivo)

// hacia arriba (0), gira derecha → (0+1)%4 = 1 = RIGHT 
// a la derecha (1), gira izquierda → (1+3)%4 = 0 = UP 

typedef struct {
    int8_t x;   
    int8_t y;  
} Pos;

// Estado del juego 
static Pos  snake[MAX_LEN]; //posiciones de la serpiente 
static int  snake_len;
static int  direction; // (DIR_UP, DIR_RIGHT, DIR_DOWN, DIR_LEFT)
static int  next_direction;
static Pos  apple;
static int  speed_ms;
static int  game_over;

static uint8_t fb_red[8];
static uint8_t fb_green[8];

static uint32_t rng_state = 1; //numeros aleatorios 
static uint32_t rand_next(void){ //generador nunmneros aleatorios
    rng_state = rng_state * 1664525u + 1013904223u;
    return rng_state;
}
static int rand_range(int max){
    return (int)(rand_next() % (uint32_t)max);
}


static void gpio_init_all(void)
{
    gpio_config_t cfg;
    cfg.intr_type    = GPIO_INTR_DISABLE;
    cfg.mode         = GPIO_MODE_OUTPUT;
    cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    cfg.pull_up_en   = GPIO_PULLUP_DISABLE;

    //  filas en HIGH 
    for (int i = 0; i < 8; i++) {
        cfg.pin_bit_mask = (1ULL << ROW_PINS[i]);
        gpio_config(&cfg);
        gpio_set_level(ROW_PINS[i], 1);
    }

    // columnas rojas en HIGH (apagado)
    for (int i = 0; i < 8; i++) {
        cfg.pin_bit_mask = (1ULL << COLR_PINS[i]);
        gpio_config(&cfg);
        gpio_set_level(COLR_PINS[i], 1);
    }

    // columnas verdes  
    for (int i = 0; i < 8; i++) {
        if (COLG_PINS[i] == -1) continue;
        cfg.pin_bit_mask = (1ULL << COLG_PINS[i]);
        gpio_config(&cfg);
        gpio_set_level(COLG_PINS[i], 1);
    }

    // botón izquierdo y derecho 
    gpio_config_t btn_cfg;
    btn_cfg.intr_type    = GPIO_INTR_DISABLE;
    btn_cfg.mode         = GPIO_MODE_INPUT;
    btn_cfg.pull_up_en   = GPIO_PULLUP_DISABLE;   
    btn_cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;

    btn_cfg.pin_bit_mask = (1ULL << BTN_LEFT);
    gpio_config(&btn_cfg);

    btn_cfg.pin_bit_mask = (1ULL << BTN_RIGHT);
    gpio_config(&btn_cfg);
}



static void fb_clear(void){ //empieza todo apagado
    memset(fb_red,   0, sizeof(fb_red));
    memset(fb_green, 0, sizeof(fb_green));
}

static void fb_set_red(int col, int row){ //enciende led rojo en posición (col, row)
    if (col < 0 || col > 7 || row < 0 || row > 7) return;
    //si la posición está fuera de la matriz, no hace nada.
    fb_red[row] |= (uint8_t)(1u << (7 - col));
}

static void fb_set_green(int col, int row){ // enciende led verde en posición (col, row)
    if (col < 0 || col > 7 || row < 0 || row > 7) return;
    fb_green[row] |= (uint8_t)(1u << (7 - col));
}

static void fb_set_orange(int col, int row) {//rojo + verde = naranja
    fb_set_red(col, row);
    fb_set_green(col, row);
}


static void mostrar_frame(void){
    for (int fila = 0; fila < 8; fila++){ //apagado
        for (int i = 0; i < 8; i++) {
            gpio_set_level(ROW_PINS[i],  1);   
            gpio_set_level(COLR_PINS[i], 1);   
            if (COLG_PINS[i] != -1) {
                gpio_set_level(COLG_PINS[i], 1); 
            }
        }
        for (int col = 0; col < 8; col++) { //columnas segun fb_red y fb_green
            int bit_r = (fb_red[fila]   >> (7 - col)) & 1;
            int bit_g = (fb_green[fila] >> (7 - col)) & 1;
            gpio_set_level(COLR_PINS[col], bit_r ? 0 : 1);
            //Si bit_r=1 → LOW en cátodo → LED rojo ENCIENDE
            //Si bit_r=0 → HIGH en cátodo → LED rojo APAGADO */
            if (COLG_PINS[col] != -1) {
                gpio_set_level(COLG_PINS[col], bit_g ? 0 : 1);
            }
        }
        gpio_set_level(ROW_PINS[fila], 0); //filas
        esp_rom_delay_us(2000);
    }
}

static int btn_izquierda_presionado(void){
    static int     ultimo_estado = 1;
    static int64_t tiempo_bajo   = 0;
    int cur = gpio_get_level(BTN_LEFT);
    if (ultimo_estado == 1 && cur == 0)    {
        // Acaba de bajar (flanco de bajada)
        tiempo_bajo   = esp_timer_get_time();
        ultimo_estado = 0;
    }
    else if (ultimo_estado == 0 && cur == 1)    {
        // Acaba de subir (flanco de subida = soltó el botón)
        ultimo_estado = 1;
        int64_t duracion = esp_timer_get_time() - tiempo_bajo;

        if (duracion > 50000)
        {
            // Estuvo presionado más de 50ms → pulsación válida
            return 1;
        }
        // Si fue menos de 50ms → rebote, se ignora
    }

    return 0;
}

static int btn_derecha_presionado(void){
    static int     ultimo_estado = 1;
    static int64_t tiempo_bajo   = 0;
    int cur = gpio_get_level(BTN_RIGHT);
    if (ultimo_estado == 1 && cur == 0)    {
        tiempo_bajo   = esp_timer_get_time();
        ultimo_estado = 0;
    }
    else if (ultimo_estado == 0 && cur == 1)    {
        ultimo_estado = 1;
        int64_t duracion = esp_timer_get_time() - tiempo_bajo;
        if (duracion > 50000) return 1;
    }
    return 0;
}

//lógica del juego

static void colocar_manzana(void){
    Pos candidata;
    int valida;

    do { //genera posicion aleatoria 
        candidata.x = (int8_t)(GRID_OFFSET + rand_range(GRID_SIZE));
        candidata.y = (int8_t)(GRID_OFFSET + rand_range(GRID_SIZE));
        valida = 1; 

        for (int i = 0; i < snake_len; i++) { //posicion no pertenece a la serpiente
            if (snake[i].x == candidata.x && snake[i].y == candidata.y) {
                valida = 0; 
                break;
            }
        }
    } while (!valida);
    apple = candidata;
}

static void iniciar_juego(void){
    rng_state = (uint32_t)esp_timer_get_time();
    //condiciones iniciales
    snake_len      = 3;
    direction      = DIR_RIGHT;
    next_direction = DIR_RIGHT;
    speed_ms       = SPEED_INIT;
    game_over      = 0;
    snake[0].x = 4; snake[0].y = 3;   //cabeza 
    snake[1].x = 3; snake[1].y = 3;   //cuerpo 
    snake[2].x = 2; snake[2].y = 3;   //cola 

    colocar_manzana();
}

static void construir_framebuffer(void){
    fb_clear();

    for (int i = 0; i < 8; i++) { //marco rojo
        fb_set_red(i, 0);   
        fb_set_red(i, 7);   
        fb_set_red(0, i);   
        fb_set_red(7, i);   
    }

    fb_set_red(apple.x, apple.y); //dibuja manzana

    for (int i = 1; i < snake_len; i++) { //dibuja cuerpo serpiente
        fb_set_green(snake[i].x, snake[i].y);
    }
    fb_set_orange(snake[0].x, snake[0].y); //dibuja cabeza serpiente
}

static void mover_serpiente(void){
    direction = next_direction; //elegida por el boton 
    Pos nueva_cabeza = snake[0]; 

    if (direction == DIR_UP)    nueva_cabeza.y--;
    if (direction == DIR_DOWN)  nueva_cabeza.y++;
    if (direction == DIR_LEFT)  nueva_cabeza.x--;
    if (direction == DIR_RIGHT) nueva_cabeza.x++;

    //Detección colisión pared
    if (nueva_cabeza.x < GRID_OFFSET ||
        nueva_cabeza.x >= GRID_OFFSET + GRID_SIZE ||
        nueva_cabeza.y < GRID_OFFSET ||
        nueva_cabeza.y >= GRID_OFFSET + GRID_SIZE){
        game_over = 1;
        return;
    }

    //Detección colisión cuerpo
    for (int i = 0; i < snake_len; i++) {
        if (snake[i].x == nueva_cabeza.x &&
            snake[i].y == nueva_cabeza.y){
            game_over = 1;
            return;
        }
    }

    int comio = (nueva_cabeza.x == apple.x && nueva_cabeza.y == apple.y);
    // 1 si la nueva cabeza cae exactamente sobre la manzana, 0 si no.


    if (comio && snake_len < MAX_LEN) {
        for (int i = snake_len; i > 0; i--) { //crecer
            snake[i] = snake[i - 1];
        }
        snake_len++;
    } else {
        for (int i = snake_len - 1; i > 0; i--) { //no crecer, solo mover
            snake[i] = snake[i - 1];
        }
    }

    snake[0] = nueva_cabeza;

    if (comio) { //velocidad aunmenta cada vez que come una manzana
        speed_ms -= SPEED_DELTA;
        if (speed_ms < SPEED_MIN) {
            speed_ms = SPEED_MIN;
        }
        colocar_manzana();
    }
}

static void animacion_muerte(void){
    for (int parpadeo = 0; parpadeo < 5; parpadeo++)    {
        memset(fb_red,   0xFF, sizeof(fb_red)); //matriz en rojo
        memset(fb_green, 0x00, sizeof(fb_green));
        for (int f = 0; f < 18; f++) {
            mostrar_frame();
        }
        fb_clear();
        for (int f = 0; f < 18; f++) {
            mostrar_frame();
        }
    }
}


void app_main(void)
{
    gpio_init_all();
    iniciar_juego();

    int frames_por_movimiento = speed_ms / FRAME_MS;
    int contador_frames = 0;

    while (1)
    {
        if (game_over)
        {
            animacion_muerte();
            iniciar_juego();
            frames_por_movimiento = speed_ms / FRAME_MS;
            contador_frames = 0;
            continue; //salta al inicio del while(1) para reiniciar el juego inmediatamente
        }

        //lectura de botones y actualización de dirección
        if (btn_izquierda_presionado()) {
            next_direction = (direction + 3) % 4;
        }

        if (btn_derecha_presionado()) {
            next_direction = (direction + 1) % 4;
        }

        contador_frames++;

        if (contador_frames >= frames_por_movimiento){ //ya se puede mover la serpiente?
            contador_frames = 0;
            mover_serpiente();
            frames_por_movimiento = speed_ms / FRAME_MS;
            if (frames_por_movimiento < 1) frames_por_movimiento = 1;
        }

        construir_framebuffer(); //dibuja el estado actual del juego en fb_red y fb_green
        mostrar_frame(); // muestra  en la matriz
    }
}
