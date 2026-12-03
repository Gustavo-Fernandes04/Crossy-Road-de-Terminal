/*
 * ============================================================================
 * PROJETO DE SISTEMAS OPERACIONAIS - CROSSY ROAD DE TERMINAL
 * ============================================================================
 * ARQUITETURA DE CONCORRÊNCIA E SINCRONIZAÇÃO:
 *
 * 1. THREADS (<thread>):
 *    - Thread Principal (main): Dedicada exclusivamente à leitura bloqueante do
 *      teclado (lerTecla) e processamento imediato dos comandos do jogador.
 *    - Threads das Faixas (executarFaixa): 10 threads independentes (uma por
 *      linha da pista). Cada thread dorme por seu próprio 'intervaloMs' e move
 *      seus carros continuamente, mesmo enquanto o jogador está parado.
 *    - Thread Produtora (gerarCarros): Responsável por criar novos carros nas
 *      faixas conforme a disponibilidade de vagas no semáforo contador.
 *    - Thread de Renderização (loopRenderizacao): Atualiza a tela e
 *      verifica colisões em tempo real.
 *
 * 2. SEMÁFOROS (<semaphore>):
 *    - Semáforo Binário (semEstado): Implementa Exclusão Mútua (Mutex) para
 *      proteger a Região Crítica ('faixas', 'player', 'carrosAtivos' e 'maxCarrosAtual').
 *      Evita Race Conditions durante leituras e escritas simultâneas feitas pelas 13 threads ativas.
 *    - Semáforo Contador (semVagasCarros): Implementa a ideia de Produtor-Consumidor,
 *      limitando o número máximo de carros ativos na pista. A thread produtora
 *      consome permissões com acquire() e as threads das faixas devolvem com release().
 *      Ao subir de nível, release(2) expande dinamicamente esse limite.
 * ============================================================================
 */

#include <iostream>
#include <vector>
#include <string>
#include <csignal>
#include <thread>    // Biblioteca padrão C++ para criação e gerenciamento de threads
#include <chrono>    // Biblioteca para controle de tempo (sleep_for)
#include <atomic>    // Biblioteca para variáveis atômicas seguras entre threads
#include <semaphore> // Biblioteca padrão C++20 para semáforos binários e contadores
#include <cstdlib>   // Para rand() e srand() na geração aleatória de carros
#include <ctime>     // Para time() na semente aleatória
#include <algorithm> // Para std::max e std::min

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <conio.h>
    #include <windows.h>
#else
    #include <termios.h>
    #include <unistd.h>
#endif

// Configurações do mapa e limites de recursos
const int ALTURA = 12;
const int LARGURA = 34;
const int CARROS_INICIAIS = 10;      // Limite inicial de carros simultâneos no Nível 1
const int MAX_ABSOLUTO_CARROS = 24;  // Teto máximo suportado pelo semáforo contador

// Códigos de cores ANSI nativos do terminal (zero dependências externas)
const std::string COR_RESET    = "\033[0m";
const std::string COR_VERDE    = "\033[1;32m"; // Jogador (@)
const std::string COR_VERMELHO = "\033[1;31m"; // Carros (#)
const std::string COR_AMARELO  = "\033[1;33m"; // Linha de chegada (=) e HUD
const std::string COR_CIANO    = "\033[1;36m"; // Bordas e zona segura (.)
const std::string COR_CINZA    = "\033[90m";   // Asfalto (-)

// --- ESTRUTURAS DE DADOS (Opção A) ---
struct Jogador {
    int x = LARGURA / 2;
    int y = ALTURA - 1;
    int vidas = 3;
    int pontos = 0;
    int nivel = 1;
};

struct Carro {
    int x;
    int largura;
};

struct Faixa {
    int y;              // Linha da pista (1 até ALTURA - 2)
    int direcao;        // 1 (direita) ou -1 (esquerda)
    int intervaloMs;    // Velocidade (usada no sleep_for a partir da Fase 2)
    std::vector<Carro> carros;
};

// Estado global do jogo (recursos compartilhados entre as threads - Seção Crítica)
Jogador player;
std::vector<Faixa> faixas;
int carrosAtivos = 0;                     // Quantidade atual de carros na pista
int maxCarrosAtual = CARROS_INICIAIS;     // Teto dinâmico atual de vagas liberadas
std::atomic<bool> jogando{true};          // Flag atômica para encerramento seguro das threads

// --- SEMÁFOROS (Fase 3 e Fase 4) ---
// 1. Semáforo Binário (Exclusão Mútua / Mutex):
// Garante que apenas uma thread por vez leia ou altere 'faixas', 'player' e contadores,
// eliminando condições de corrida (Race Conditions) na seção crítica.
std::binary_semaphore semEstado{1};

// 2. Semáforo Contador (Produtor-Consumidor com expansão dinâmica):
// Teto de template = MAX_ABSOLUTO_CARROS (24), inicializado com CARROS_INICIAIS (10).
// A thread geradora consome vagas com acquire() e as threads das faixas devolvem com release().
// Nos níveis ímpares de progressão, release(2) injeta novas vagas no semáforo.
std::counting_semaphore<MAX_ABSOLUTO_CARROS> semVagasCarros{CARROS_INICIAIS};

#ifndef _WIN32
struct termios terminalOriginal;

void restaurarTerminal() {
    tcsetattr(STDIN_FILENO, TCSANOW, &terminalOriginal);
    std::cout << "\033[?25h" << COR_RESET << std::flush; // Mostra o cursor novamente
}

void configurarTerminalLinux() {
    tcgetattr(STDIN_FILENO, &terminalOriginal);
    atexit(restaurarTerminal); // Garante restauração ao sair normalmente
    signal(SIGINT, [](int) { exit(0); }); // Garante restauração no Ctrl+C

    struct termios raw = terminalOriginal;
    raw.c_lflag &= ~(ICANON | ECHO); // Lê tecla imediata sem ecoar na tela
    tcsetattr(STDIN_FILENO, TCSANOW, &raw);
}
#endif

// --- LEITURA DE TECLADO NATIVA (Opção B) ---
char lerTecla() {
#ifdef _WIN32
    return _getch();
#else
    char c = 0;
    if (read(STDIN_FILENO, &c, 1) < 0) return 0;
    return c;
#endif
}

// Inicializa a estrutura das faixas (os carros serão produzidos dinamicamente pela threadProdutora)
void inicializarMapa() {
    faixas.clear();
    for (int y = 1; y < ALTURA - 1; y++) {
        Faixa f;
        f.y = y;
        f.direcao = (y % 2 == 0) ? 1 : -1;
        f.intervaloMs = 145 + (y * 22);
        faixas.push_back(f);
    }
}

// --- THREAD PRODUTORA DE CARROS (Produtor-Consumidor) ---
// Gera novos carros nas faixas enquanto houver vagas disponíveis no semáforo contador.
// PREVENÇÃO DE DEADLOCK: Esta thread sempre adquire 'semVagasCarros' ANTES de 'semEstado'.
// Se fizesse o inverso, poderia travar 'semEstado' enquanto dorme por falta de vagas,
// impedindo as faixas de moverem carros para fora e liberarem vagas.
void gerarCarros() {
    while (jogando) {
        // Consome 1 vaga do semáforo contador. Se 'carrosAtivos == maxCarrosAtual',
        // esta thread dorme no SO (sem espera ocupada) até algum carro sair da pista.
        semVagasCarros.acquire();

        if (!jogando) break;

        int indiceFaixa = std::rand() % faixas.size();
        int larguraCarro = 3 + (std::rand() % 2); // Largura 3 ou 4 caracteres
        bool geradoComSucesso = false;

        // Entra na seção crítica para inserir o carro na faixa escolhida
        semEstado.acquire();
        Faixa& f = faixas[indiceFaixa];
        int spawnX = (f.direcao == 1) ? (1 - larguraCarro) : (LARGURA - 1);

        // Evita sobrepor um carro que acabou de nascer na mesma entrada da faixa
        bool entradaLivre = true;
        for (const auto& c : f.carros) {
            if (std::abs(c.x - spawnX) <= larguraCarro + 2) {
                entradaLivre = false;
                break;
            }
        }

        if (entradaLivre) {
            f.carros.push_back({spawnX, larguraCarro});
            carrosAtivos++;
            geradoComSucesso = true;
        }
        semEstado.release(); // Libera o acesso ao estado global

        // Se a entrada da faixa sorteada estava ocupada, devolve a vaga ao semáforo contador
        if (!geradoComSucesso) {
            semVagasCarros.release();
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(160));
    }
}

// --- THREAD DE FAIXA (Ambiente Concorrente / Consumidor de Vagas) ---
// Cada faixa executa esta função em uma thread independente, movendo seus carros
// continuamente mesmo enquanto a thread principal aguarda o input do usuário.
void executarFaixa(int indice) {
    while (jogando) {
        // Lê o intervalo atual dentro da seção crítica (pois pode mudar ao subir de nível)
        semEstado.acquire();
        int esperaAtual = faixas[indice].intervaloMs;
        semEstado.release();

        std::this_thread::sleep_for(std::chrono::milliseconds(esperaAtual));

        if (!jogando) break;

        // Entra na seção crítica antes de modificar o vetor de carros da faixa
        semEstado.acquire();

        auto& carros = faixas[indice].carros;
        int dir = faixas[indice].direcao;

        for (auto it = carros.begin(); it != carros.end(); ) {
            it->x += dir;

            // Verifica se o carro saiu completamente dos limites da pista
            bool saiuDaTela = (dir == 1 && it->x >= LARGURA - 1) ||
                              (dir == -1 && (it->x + it->largura) <= 1);

            if (saiuDaTela) {
                it = carros.erase(it); // Remove o carro da faixa
                carrosAtivos--;
                // Devolve 1 vaga ao semáforo contador, acordando a thread produtora se necessário
                semVagasCarros.release();
            } else {
                ++it;
            }
        }

        semEstado.release(); // Sai da seção crítica
    }
}

// Verifica se o jogador ocupou a mesma célula de algum carro na faixa atual
// (Deve ser chamada dentro de uma seção crítica protegida por semEstado)
void verificarColisaoInterno() {
    // Linha 0 (chegada) e linha ALTURA - 1 (zona segura) não possuem faixas de carros
    if (player.y <= 0 || player.y >= ALTURA - 1) return;

    const Faixa& faixaAtual = faixas[player.y - 1];
    for (const auto& carro : faixaAtual.carros) {
        if (player.x >= carro.x && player.x < carro.x + carro.largura) {
            player.vidas--;
            // Reposiciona o jogador na zona segura inicial
            player.x = LARGURA / 2;
            player.y = ALTURA - 1;

            if (player.vidas <= 0) {
                jogando = false;
            }
            break;
        }
    }
}

// --- RENDERIZAÇÃO ANSI COM BUFFER E CORES (Opção A + Opção B) ---
void desenharTela() {
    // 1. Cria o buffer vazio da tela
    std::vector<std::string> buffer(ALTURA, std::string(LARGURA, ' '));

    // 2. Desenha bordas, chegada e zona segura
    for (int y = 0; y < ALTURA; y++) {
        for (int x = 0; x < LARGURA; x++) {
            if (x == 0 || x == LARGURA - 1) {
                buffer[y][x] = '|';
            } else if (y == 0) {
                buffer[y][x] = '='; // Chegada
            } else if (y == ALTURA - 1) {
                buffer[y][x] = '.'; // Zona segura
            } else {
                buffer[y][x] = '-'; // Asfalto
            }
        }
    }

    // Seção crítica: garante leitura consistente de 'faixas' e 'player' durante colisão e desenho
    semEstado.acquire();

    verificarColisaoInterno();

    // 3. Desenha os carros de cada faixa no buffer
    for (const auto& faixa : faixas) {
        for (const auto& carro : faixa.carros) {
            for (int i = 0; i < carro.largura; i++) {
                int posX = carro.x + i;
                if (posX > 0 && posX < LARGURA - 1) {
                    buffer[faixa.y][posX] = '#';
                }
            }
        }
    }

    // 4. Desenha o jogador por cima de tudo
    buffer[player.y][player.x] = '@';

    // Copia os valores do HUD antes de soltar o semáforo para fazer I/O fora da seção crítica
    int vidasAtual = player.vidas;
    int pontosAtual = player.pontos;
    int nivelAtual = player.nivel;
    int ativosAtual = carrosAtivos;
    int limiteAtual = maxCarrosAtual;

    semEstado.release(); // Libera o estado antes de realizar I/O pesado no terminal

    // 5. Monta um único bloco de saída com cores ANSI e reposiciona o cursor (sem piscar)
    std::string quadro = "\033[H";
    quadro += COR_AMARELO + "=== Crossy Road Terminal | Nivel: " + std::to_string(nivelAtual) +
              " | Vidas: " + std::to_string(vidasAtual) +
              " | Pts: " + std::to_string(pontosAtual) +
              " | Carros: " + std::to_string(ativosAtual) + "/" + std::to_string(limiteAtual) +
              " ===" + COR_RESET + "\n";

    for (int y = 0; y < ALTURA; y++) {
        for (int x = 0; x < LARGURA; x++) {
            char c = buffer[y][x];
            if (c == '@')      quadro += COR_VERDE + c + COR_RESET;
            else if (c == '#') quadro += COR_VERMELHO + c + COR_RESET;
            else if (c == '=') quadro += COR_AMARELO + c + COR_RESET;
            else if (c == '|' || c == '.') quadro += COR_CIANO + c + COR_RESET;
            else               quadro += COR_CINZA + c + COR_RESET;
        }
        quadro += "\n";
    }

    if (jogando) {
        quadro += "Controles: W A S D | Q para sair                              \n";
    } else {
        quadro += COR_VERMELHO + "GAME OVER! Pressione qualquer tecla para encerrar...          " + COR_RESET + "\n";
    }

    std::cout << quadro << std::flush;
}

// --- THREAD DE RENDERIZAÇÃO E COLISÃO ---
// Atualiza a tela continuamente (~30 FPS) e detecta atropelamentos em tempo real
void loopRenderizacao() {
    while (jogando) {
        desenharTela();
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }
    // Desenha o quadro final exibindo a mensagem de encerramento / Game Over
    desenharTela();
}

// Aplica a progressão de dificuldade alternada ao cruzar a pista
// (Chamada dentro da seção crítica de processarMovimento)
void avancarNivel() {
    player.pontos += 100;
    player.nivel++;
    player.x = LARGURA / 2;
    player.y = ALTURA - 1;

    // Alterna entre aumentar a velocidade das threads (níveis pares)
    // e aumentar a capacidade máxima de carros no semáforo contador (níveis ímpares)
    if (player.nivel % 2 == 0) {
        for (auto& f : faixas) {
            f.intervaloMs = std::max(45, static_cast<int>(f.intervaloMs * 0.88));
        }
    } else {
        int incremento = std::min(2, MAX_ABSOLUTO_CARROS - maxCarrosAtual);
        if (incremento > 0) {
            maxCarrosAtual += incremento;
            // Injeta novas permissões no semáforo contador em tempo de execução
            semVagasCarros.release(incremento);
        }
    }
}

void processarMovimento(char tecla) {
    if (!jogando) return;

    // Entra na seção crítica para atualizar as coordenadas e pontuação do jogador com segurança
    semEstado.acquire();

    if ((tecla == 'w' || tecla == 'W') && player.y > 0) player.y--;
    else if ((tecla == 's' || tecla == 'S') && player.y < ALTURA - 1) player.y++;
    else if ((tecla == 'a' || tecla == 'A') && player.x > 1) player.x--;
    else if ((tecla == 'd' || tecla == 'D') && player.x < LARGURA - 2) player.x++;
    else if (tecla == 'q' || tecla == 'Q') jogando = false;

    // Chegou ao topo: avança de nível e aplica dificuldade alternada
    if (player.y == 0) {
        avancarNivel();
    }

    semEstado.release(); // Libera o semáforo binário
}

int main() {
    std::srand(static_cast<unsigned>(std::time(nullptr)));

#ifdef _WIN32
    // Habilita suporte a códigos ANSI no terminal do Windows 10/11
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD dwMode = 0;
    GetConsoleMode(hOut, &dwMode);
    SetConsoleMode(hOut, dwMode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
#else
    configurarTerminalLinux();
#endif

    std::cout << "\033[2J\033[?25l"; // Limpa tela inicial e esconde cursor
    inicializarMapa();

    // 1. Dispara 1 thread independente para cada faixa da pista
    std::vector<std::thread> threadsFaixas;
    for (int i = 0; i < (int)faixas.size(); i++) {
        threadsFaixas.emplace_back(executarFaixa, i);
    }

    // 1.1 Dispara a thread produtora de carros (controlada pelo semáforo contador)
    std::thread threadProdutora(gerarCarros);

    // 2. Dispara a thread de renderização e detecção de colisões
    std::thread threadRender(loopRenderizacao);

    // 3. A thread principal (main) fica dedicada à leitura bloqueante do teclado
    while (jogando) {
        char tecla = lerTecla();
        processarMovimento(tecla);
    }

    // Desbloqueia a thread produtora caso ela esteja aguardando vaga no semáforo contador
    semVagasCarros.release(MAX_ABSOLUTO_CARROS);

    // 4. Sincroniza e aguarda o encerramento limpo de todas as threads antes de sair
    if (threadProdutora.joinable()) {
        threadProdutora.join();
    }
    for (auto& t : threadsFaixas) {
        if (t.joinable()) t.join();
    }
    if (threadRender.joinable()) {
        threadRender.join();
    }

#ifdef _WIN32
    std::cout << "\033[?25h" << COR_RESET;
#endif
    std::cout << "\nJogo encerrado! Nivel alcancado: " << player.nivel
              << " | Pontuacao final: " << player.pontos << "\n";
    return 0;
}