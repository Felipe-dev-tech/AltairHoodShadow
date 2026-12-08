# Altair Hood Shadow

**[Português](#português) · [English](#english)**

![Antes / depois — before / after](images/close_antes_depois.png)

---

## Português

Plugin `.asi` para **Assassin's Creed — Director's Cut (PC, DX9)** que aprofunda a sombra do capuz no rosto do Altaïr, no estilo das artes oficiais:

- os **olhos somem na sombra**, incluindo o brilho e o reflexo;
- a testa e as órbitas ficam escuras, com transição suave até o meio do nariz;
- **nariz, boca, bigode e barba continuam naturais**: não é um rosto pintado de escuro;
- a sombra é **fixa**, inclusive sob sol forte (ela também apaga o brilho especular do rosto);
- **só o Altaïr** é afetado: outros personagens (ex.: Rafiq) continuam como no original.

Modelo, roupa e texturas continuam os originais. **Nenhum arquivo do jogo é alterado.**

### Antes e depois
| Close, interior | Telhado, câmera acima |
|---|---|
| ![close](images/close_antes_depois.png) | ![telhado](images/telhado_antes_depois.png) |

![corpo inteiro](images/corpo_antes_depois.png)

*À esquerda o jogo original, à direita com o mod. Imagens geradas pelo próprio jogo, com e sem o plugin.*

### Requisitos
- Assassin's Creed Director's Cut (Steam), executável **DX9** (`AssassinsCreed_Dx9.exe`).
- Um **carregador de `.asi`** na pasta do jogo, que carregue `scripts\*.asi`: por exemplo, o [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) ou o `dinput8.dll` que acompanha o ModernFixes.
- Windows 10 ou 11.

### Instalação
1. Baixe `AltairHoodShadow.asi` e `AltairHoodShadow.ini` na página de [Releases](../../releases).
2. Copie os dois arquivos para `<pasta do jogo>\scripts\`.

Ou, com o jogo fechado, coloque o `.asi` ao lado dos scripts deste repositório e rode:
```
powershell -ExecutionPolicy Bypass -File Install-HoodShadow.ps1
```
- O script encontra a pasta do jogo pela Steam; se não encontrar, use `-Game "<pasta do jogo>"`.
- Ele só copia os dois arquivos, preserva um `.ini` que já exista e registra hashes da pasta do jogo antes e depois em `hashes\`, como prova de que nada do jogo foi alterado.

**Desinstalar:** rode `Uninstall-HoodShadow.ps1` ou apague `scripts\AltairHoodShadow.*`.

### Tecla F9
**F9** liga e desliga o efeito (rosto e olhos juntos) durante o jogo, para comparar. Só funciona com a janela do jogo em primeiro plano. A tecla pode ser trocada no `.ini`.

### Configuração (`scripts\AltairHoodShadow.ini`, com o jogo fechado)
| Opção | Padrão | Função |
|---|---|---|
| `Enabled` | 1 | 0 = plugin inativo (nenhum gancho instalado) |
| `EffectOnAtStart` | 1 | efeito ligado ao abrir o jogo |
| `ToggleKey` | 120 (F9) | tecla liga/desliga ([código virtual-key](https://learn.microsoft.com/windows/win32/inputdev/virtual-key-codes), em decimal) |
| `EyeFactor` | 0.15 | brilho dos olhos (1 = original). Abaixo de ~0.08 eles começam a parecer buracos |
| `FaceMode` | 1 | 1 = máscara de sombra; 0 = escurecimento uniforme (modo de teste) |
| `MaskSpecular` | 1 | a sombra também apaga o brilho especular do rosto (sombra fixa sob sol) |
| `FaceFactor` | 0.50 | só no modo uniforme |
| `SummaryIntervalSec` | 10 | intervalo dos resumos no log |
| `OnlyProcess` | AssassinsCreed_Dx9.exe | processo em que o plugin age |

### Compatibilidade
Testado com **ReShade 6.8.0** e **ModernFixes 2.2.0**, além de EaglePatchAC1, SubtitleSynchAC1 e AC1MapMarkers.
- **ReShade:**
  - o plugin age **abaixo** do ReShade, na função `DrawIndexedPrimitive` do `d3d9.dll` do sistema, e não muda a forma como o ReShade inicializa;
  - os draws do próprio ReShade (menu e efeitos) são identificados e **nunca** são alterados;
  - os efeitos do ReShade continuam funcionando normalmente.
- **ModernFixes:**
  - o plugin não troca nenhuma entrada de vtable, então não disputa os ganchos do ModernFixes;
  - as leituras de textura usam as funções originais do `d3d9.dll`, sem passar pelos ganchos dele.
- **Segurança:**
  - se encontrar código de outro módulo onde não esperava, o plugin **fica inativo** e registra o motivo;
  - toda alteração de estado é desfeita logo após o draw e **conferida**; se houver divergência, o efeito é desligado;
  - o log fica em `scripts\AltairHoodShadow_AssassinsCreed_Dx9.log`.
- **Limitações:**
  - só o executável DX9 (o DX10 não é suportado; nele o plugin não faz nada);
  - o reconhecimento é pelo conteúdo das texturas originais do rosto e dos olhos do Altaïr. Mods que substituem essas texturas impedem o efeito, mas o jogo segue normal.

### Como funciona
- **Rosto:** no draw do rosto do Altaïr, o plugin troca temporariamente duas texturas:
  - a de oclusão (estágio 2, que o shader do jogo multiplica na cor da pele antes de toda a luz difusa) recebe a **máscara de sombra**;
  - o mapa especular recebe uma cópia da textura do rosto multiplicada pela máscara, **gerada em memória** a partir da textura do próprio jogo.
- **Olhos:** no draw dos olhos do Altaïr, as constantes de neblina do shader fazem a cor final do olho (com brilho e reflexo) ser multiplicada por `EyeFactor`. O draw dos olhos nunca é pulado.
- **Restauração:** logo depois de cada draw, as texturas e constantes originais são restauradas e conferidas.
- **Reconhecimento:** pelo hash do conteúdo das texturas e do bytecode dos shaders (`src/catalog.h`), nunca por endereço de memória.

**A máscara** (`mask/mascara_oclusao_v3.png`) foi **calculada por nós**: é um campo de sombra gerado a partir da geometria do rosto, no espaço de UV da textura do rosto. Não é uma textura extraída do jogo. Ela vai embutida no `.asi` (`src/mask_v3.h`, gerado por `tools/make_mask_header.py`).

### Compilar
Requer o Visual Studio com MSVC x86 (o `build.cmd` usa o VS 2026 Community; ajuste o caminho do `vcvars32.bat` se necessário). Rode `build.cmd`; o resultado sai em `bin\AltairHoodShadow.asi`.

### Licença
[MIT](LICENSE). Este projeto não é afiliado à Ubisoft. *Assassin's Creed* é marca da Ubisoft Entertainment. Nenhum arquivo do jogo está incluído.

---

## English

An `.asi` plugin for **Assassin's Creed — Director's Cut (PC, DX9)** that deepens the hood shadow over Altaïr's face, in the style of the official artwork:

- the **eyes fade into the shadow**, including their shine and reflection;
- the forehead and eye sockets are darkened, with a smooth transition down to the middle of the nose;
- **the nose, mouth, moustache and beard stay natural**: it is not a face painted dark;
- the shadow is **fixed**, even under strong sunlight (it also removes the face's specular shine);
- **only Altaïr** is affected: other characters (e.g. Rafiq) look as in the original.

The model, outfit and textures stay original. **No game file is modified.**

### Before and after
| Close-up, interior | Rooftop, camera above |
|---|---|
| ![close-up](images/close_antes_depois.png) | ![rooftop](images/telhado_antes_depois.png) |

*Left: original game. Right: with the mod. Images rendered by the game itself, with and without the plugin.*

### Requirements
- Assassin's Creed Director's Cut (Steam), **DX9** executable (`AssassinsCreed_Dx9.exe`).
- An **ASI loader** in the game folder that loads `scripts\*.asi`: for example [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) or the `dinput8.dll` shipped with ModernFixes.
- Windows 10 or 11.

### Installation
1. Download `AltairHoodShadow.asi` and `AltairHoodShadow.ini` from [Releases](../../releases).
2. Copy both files into `<game folder>\scripts\`.

Or, with the game closed, put the `.asi` next to this repository's scripts and run:
```
powershell -ExecutionPolicy Bypass -File Install-HoodShadow.ps1
```
- The script finds the game through Steam; if it can't, use `-Game "<game folder>"`.
- It only copies the two files, keeps an existing `.ini`, and records hashes of the game folder before and after in `hashes\`, as proof that no game file was changed.

**Uninstall:** run `Uninstall-HoodShadow.ps1` or delete `scripts\AltairHoodShadow.*`.

### F9 key
**F9** toggles the effect (face and eyes together) in-game, so you can compare. It only works while the game window is focused. The key can be changed in the `.ini`.

### Settings (`scripts\AltairHoodShadow.ini`, with the game closed)
| Option | Default | Purpose |
|---|---|---|
| `Enabled` | 1 | 0 = plugin inactive (no hook installed) |
| `EffectOnAtStart` | 1 | effect on when the game starts |
| `ToggleKey` | 120 (F9) | toggle key ([virtual-key code](https://learn.microsoft.com/windows/win32/inputdev/virtual-key-codes), decimal) |
| `EyeFactor` | 0.15 | eye brightness (1 = original). Below ~0.08 they start to look like holes |
| `FaceMode` | 1 | 1 = shadow mask; 0 = uniform darkening (test mode) |
| `MaskSpecular` | 1 | the shadow also removes the face's specular shine (fixed shadow under sunlight) |
| `FaceFactor` | 0.50 | uniform mode only |
| `SummaryIntervalSec` | 10 | interval between log summaries |
| `OnlyProcess` | AssassinsCreed_Dx9.exe | process the plugin acts in |

### Compatibility
Tested with **ReShade 6.8.0** and **ModernFixes 2.2.0**, plus EaglePatchAC1, SubtitleSynchAC1 and AC1MapMarkers.
- **ReShade:**
  - the plugin works **below** ReShade, on the system `d3d9.dll`'s `DrawIndexedPrimitive`, and does not change how ReShade initialises;
  - ReShade's own draws (menu and effects) are identified and **never** modified;
  - ReShade effects keep working normally.
- **ModernFixes:**
  - the plugin does not replace any vtable entry, so it never competes with ModernFixes' hooks;
  - texture reads use the original `d3d9.dll` functions, bypassing its hooks.
- **Safety:**
  - if the plugin finds another module's code where it doesn't expect it, it **stays inactive** and logs why;
  - every state change is undone right after the draw and **verified**; any mismatch turns the effect off;
  - the log is at `scripts\AltairHoodShadow_AssassinsCreed_Dx9.log`.
- **Limitations:**
  - DX9 executable only (DX10 is not supported; the plugin does nothing there);
  - recognition relies on the content of Altaïr's original face and eye textures. Mods that replace those textures prevent the effect, but the game keeps working normally.

### How it works
- **Face:** during Altaïr's face draw, the plugin temporarily swaps two textures:
  - the occlusion texture (stage 2, which the game's shader multiplies into the skin colour before all diffuse lighting) gets the **shadow mask**;
  - the specular map gets a copy of the face texture multiplied by the mask, **generated in memory** from the game's own texture.
- **Eyes:** during Altaïr's eye draw, the shader's fog constants make the eye's final colour (shine and reflection included) be multiplied by `EyeFactor`. The eye draw is never skipped.
- **Restore:** right after each draw, the original textures and constants are restored and verified.
- **Recognition:** by content hash of textures and shader bytecode (`src/catalog.h`), never by memory address.

**The mask** (`mask/mascara_oclusao_v3.png`) was **computed by us**: a shadow field generated from the face geometry, in the face texture's UV space. It is not a texture extracted from the game. It is embedded in the `.asi` (`src/mask_v3.h`, generated by `tools/make_mask_header.py`).

### Building
Requires Visual Studio with MSVC x86 (`build.cmd` uses VS 2026 Community; adjust the `vcvars32.bat` path if needed). Run `build.cmd`; the output goes to `bin\AltairHoodShadow.asi`.

### License
[MIT](LICENSE). This project is not affiliated with Ubisoft. *Assassin's Creed* is a trademark of Ubisoft Entertainment. No game files are included.
