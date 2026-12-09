<p align="center">
  <img src="assets/logo.jpg" alt="BFME2 / RotWK / Edain Optimizer" width="680" />
</p>

# BFME2 / RotWK / Edain Community Performance & Visual Optimizer

Ultra-lightweight **C++17 (32-bit)** runtime hook (`winmm.dll`, compatible with Online Arena's `dinput8.dll`) and standalone single-file Windows GUI/CLI installer (`bfme-optimizer.exe`) for *The Battle for Middle-earth II*, *The Rise of the Witch-king*, and *Edain Mod*.

---

## Portugues (PT-BR)

### O que faz (100% Online / BFME Arena Safe)
- **Desbloqueio Multi-Core:** desativa `LaunchWithAffinity1` (All-in-One Launcher) e `game_singleCore.json` (Online Arena), e restaura a máscara completa de CPU via `winmm.dll`.
- **Memória e Alocação:** ativa **Low Fragmentation Heap (LFH)** em todos os heaps existentes e dinâmicos (`HeapCreate`), além de aplicar o **4GB Patch (`LARGE_ADDRESS_AWARE`)** no `game.dat`.
- **Rede P2P / Lockstep:** hooks IAT em `socket`, `WSASocketA/W` e `setsockopt` garantindo buffers UDP/TCP de **1 MB**, `TCP_NODELAY` e `SIO_UDP_CONNRESET = FALSE`.
- **Scheduler e Timer:** `timeBeginPeriod(1)` (1 ms), `HIGH_PRIORITY_CLASS` e desativação de Windows Power Throttling.
- **Pacote Visual Opcional (ReShade):** **SMAA** + **AMD CAS Sharpening** + **Vibrance** rodando na GPU (`F12` alterna Antes/Depois).
- **Patch Opcional 4000+ Tropas (`______edain_4k_perf.big`):** para partidas privadas entre amigos/primos usando o mesmo arquivo (`MaxPathfindCellsPerFrame = 24000`, `UseShadowVolumes = No`, `UseSimpleHordeDecals = Yes`, `MaxParticleCount = 1200`, `NetworkRunAheadSlack = 15`, `NetworkDisconnectTime = 30000`).

### Como usar
1. Feche o jogo.
2. Dê duplo clique em `dist/bfme-optimizer.exe` (abre a janela gráfica) e clique em **Install / Update** ou **Run Doctor**.
3. Ou via linha de comando: `bfme-optimizer.exe --doctor`, `bfme-optimizer.exe --4k-patch --visual --quiet` (ou `--restore --quiet` para reverter tudo).

---

## English

### Features (100% Online / BFME Arena CRC-Safe)
- **Multi-Core Unlock:** disables single-core affinity in *All-in-One Launcher*, *Online Arena*, and enforces full CPU affinity mask in `winmm.dll`.
- **Memory & 4GB Patch:** enables Windows **LFH** on all current and dynamic heaps (`HeapCreate`) and ensures `LARGE_ADDRESS_AWARE` on `game.dat`.
- **UDP/TCP Network Tuning:** IAT hooks on `socket`/`WSASocket`/`setsockopt` enforcing **1 MB** socket buffers, `TCP_NODELAY`, and `SIO_UDP_CONNRESET = FALSE`.
- **1ms Timer & Priority:** `timeBeginPeriod(1)`, `HIGH_PRIORITY_CLASS`, and Windows Power Throttling disabled.
- **Optional Visual Pack (ReShade):** **SMAA + CAS + Vibrance** (`F12` toggle).
- **Optional 4000+ Troops Patch (`______edain_4k_perf.big`):** for private matches where all players use the same patch.

### Build
Run `build.bat` (Visual Studio 2022 x86 tools). Output: standalone `dist/bfme-optimizer.exe`.
