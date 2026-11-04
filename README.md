# VeloOS

**VeloOS: Fast, minimal, and resilient. A low-level kernel project born from rapid prototyping and persistent debugging. Part of the 'Velo' ecosystem—engineered for performance and open-source collaboration.**

---

## 🌌 Projekt-Übersicht

VeloOS ist ein von Grund auf selbst entwickeltes, **hoch-modulares 64-Bit Bare-Metal-Betriebssystem**, das den nackten x86_64-Long-Mode direkt außerhalb der UEFI-Umgebung kontrolliert. Das System verzichtet komplett auf bestehende Linux- oder Windows-Kernelstrukturen und setzt auf eine vertikal integrierte Grafik- und Input-Pipeline für maximale Performance bei absoluter Null-Latenz.

### 🔥 Core-Features & Architektur-Meilensteine
* **Präemptives Multitasking:** Ein hardwarenaher Scheduler in `sched.c`, der Threads (wie den GUI-Compositor und die Netzwerk-Services) über den APIC-Timer-Interrupt (100 Hz Ticks) im fliegenden Wechsel synchronisiert.
* **Windows Vista Aero GUI Framework:** Ein ultraschnelles 2D-Rendering-System im Ring 0/3 mit dynamischer Laufzeit-Skalierung (Resolution Switching). Berechnet mathematische Farbverläufe, Kanten-Radius-Spans und bitweises, divisionsfreies Parallel-Alpha-Blending direkt im Triple-Buffer-Backbuffer.
* **Eigene Standard-Bibliothek (VeloLIBC):** Eine proprietäre, POSIX-ähnliche `libc`, die die Brücke zwischen hardwaregeschütztem Ring-3-Userland und dem Kernel über den modernen `syscall`/`sysret`-Mechanismus schlägt.
* **Persistent Storage (AHCI & ext4):** Eigene native Sektor-Treiber für SATA-Festplatten, die Partitionsdaten fehlerfrei über den AHCI-Controller einlesen und beschreiben.
* **Netzwerk** Ein integrierter Intel e1000 Gigabit-Netzwerktreiber mit DHCP-Lease.
* **0-Delay CMOS RTC:** Sekundengenaue Hardware-Zeitsynchronisation direkt über die I/O-Ports des Mainboard-CMOS-Chips inklusive dynamischer Sommer-/Winterzeit-RAM-Lookup-Tabellen.

### Virtuelle Konsolen & Shell
* TTY 1 ist die grafische Userspace-Sitzung; TTY 2 bis 8 verwenden eine direkte Textkonsole ohne Window-Manager und Compositor.
* `Alt`+`1` bis `Alt`+`8` schalten zwischen den Sitzungen um. `run desktop` wechselt aus der Textkonsole zur grafischen Sitzung auf TTY 1. Ein Desktop-Neustart beendet die Prozesse dieser Sitzung, setzt den Grafikzustand im Kernel zurueck und verlangt eine erneute Anmeldung.
* `Alt`+`SysRq`+`T`, `Alt`+`SysRq`+`W` und `Alt`+`SysRq`+`M` schreiben Task-, Schlafzustands- und freien-Speicherdiagnosen ins serielle Kernel-Log. Neustart-/Kill-Sequenzen wie REISUB sind nicht implementiert.
* `Super` oder ein Klick auf „VeloOS“ oeffnet das zentrierte, kachelbasierte Startmenue.
* Das Dock am unteren Bildschirmrand bietet direkte Starts fuer Dateimanager, Browser, Terminal und Setup; laufende Fenster erscheinen daneben. Geschlossene Apps werden beendet und koennen erneut gestartet werden.
* Der Dateimanager hat eine Nemo-inspirierte Orte-Seitenleiste, Pfadleiste, Dateityp-Icons und eine funktionierende Suche im aktuellen Ordner. Der Desktop-Hintergrund wird aus mehrlagigen Farbverlaeufen und Kurven generiert.
* Die Schrift verwendet 8x16-Pixel-Glyphen fuer kompakte Konsolentexte und eine 2x skalierte Variante fuer hervorgehobene UI-Titel.
* Frische Desktop- und Textkonsolen-Sitzungen verlangen die Anmeldung mit dem im Setup gespeicherten Benutzernamen. `/etc/velo.conf` speichert einen salted PBKDF2-SHA-256-Hash; das Kennwort wird vor dem Schreiben aus dem Klartextfeld entfernt.
* Textkonsolen laufen direkt gegen das gemountete VFS/ext4-Root und sind keine Initramfs-Notfallkonsole. Neue Overlay-Dateien und Verzeichnisse in den persistenten VFS-Pfaden werden im vorallokierten Speicher gesichert (maximal 256 KiB). Vorhandene ext4-Dateien werden direkt auf dem Datentraeger aktualisiert.
* Setup-Defaults ueberschreiben bestehende Benutzerdaten nicht: insbesondere bleibt `/etc/hostname` nach einer Aenderung persistent und ist beim naechsten Start die aktive Hostname-Quelle. Der Setup-Hostname wird nur beim erstmaligen Anlegen der Datei gesetzt.
* Im Setup müssen Passwort und Bestätigung übereinstimmen; ein leeres Kennwort wird abgelehnt. Das Setup verlangt außerdem eine ausdrückliche Zeitzonenauswahl und ein erkanntes Ziellaufwerk, das mindestens so gross wie das Quelllaufwerk ist. Erst nach Laufwerksauswahl und Klick auf „Installieren“ wird das gesamte Quelllaufwerk kopiert; das Ziel wird dabei vollstaendig ueberschrieben.
* Der Bootloader laedt derzeit Kernel und EFI-Dateien, aber kein Installationsabbild des Root-Dateisystems in den RAM. Das Setup klont die Quellplatte statt eine Linux-artige Dateiinstallation mit Partitionierung und persistenter Erstellung/Umbenennung von Dateien und Verzeichnissen durchzufuehren. Die Setup-Konfiguration ist im Live-Image mit einem echten ext4-Datenblock vorallokiert und wird nach dem Schreiben zurueckgelesen und geprueft.
* Das TTY-Modell folgt virtuellen Konsolen (VTs); die grafische Sitzung ist ein Userspace-Desktop auf einer VT und nicht selbst ein Kernel-TTY. Desktop auf TTY 1 ist eine bewusste VeloOS-Zuordnung.


---

## 📜 Rechtliche Hinweise & Urheberrecht (Copyright Protection)

### ⚠️ STRENGER RECHTLICHER SCHUTZ – URHEBERRECHTSHINWEIS
**Copyright © 2026 by Vantix (vntx-labs). Alle Rechte vorbehalten.**

Dieses Betriebssystem-Repository, einschließlich aller Quellcodes (`.c`, `.h`), Assembler-Dateien, Skripte, Makefiles, Binärdaten und visuellen Assets (Vantix-Logo-Schwung, optimierte Ordner-Icons), unterliegt dem **strengen Schutz des internationalen Urheberrechts (Copyright Law)**.

* **Keine unautorisierte Vervielfältigung (No Derivates / No Cloning):** Es ist strikt untersagt, den Code dieses Projekts zu kopieren, zu klonen, in eigene Repositories zu forken (außer zum Zweck von Pull Requests an dieses Upstream-Projekt), unter anderem Namen zu veröffentlichen oder Teile davon in andere Projekte einzubauen.
* **Keine kommerzielle Nutzung:** Jegliche kommerzielle Verwertung, Nutzung in proprietären Systemen oder der Verkauf von Binär-Images (`.efi`, `.img`), die auf diesem Code basieren, ist illegal und wird rechtlich verfolgt.
* **Anonymitätsschutz:** Die Identität des Kern-Entwicklers (**Vantix / vntx-labs**) ist im digitalen Raum vollständig isoliert und geschützt. Jegliche Versuche, diese Online-Identität mit realen Identitäten zu verknüpfen, verletzen die Privatsphäre und haben rechtliche Konsequenzen.

### 🤝 Bestimmungen zur Mitarbeit (Contribution Policy)
Wie in der beiliegenden `LICENSE` definiert, ist eine **Mitarbeit und Code-Kooperation ausdrücklich erlaubt und erwünscht**, solange sie unter folgenden Bedingungen stattfindet:

1. **Pull Requests:** Code-Verbesserungen, Bugfixes (z. B. beim FAT32-Unterverzeichnis-Routing) und Feature-Erweiterungen müssen über offizielle Pull Requests eingereicht werden.
2. **Rechteübertragung:** Mit dem Einreichen eines Pull Requests oder Beitrags stimmst du zu, dass dein bereitgestellter Code automatisch Teil des geschützten VeloOS-Ökosystems wird und den gleichen strengen Urheberrechtsbestimmungen von Vantix unterliegt.
3. **Open-Source-Erhalt:** Das Projekt bleibt als kollaboratives Low-Level-Meisterwerk sichtbar, ist aber vor Diebstahl und unautorisierten Forks geschützt.

---

## 🛠️ Build & Ausführung (Host-Setup)

Um VeloOS mit nativer Hardware-Geschwindigkeit und absolutem 0-Lag auf deinem Linux Mint-System zu emulieren, wird ein Prozessor-Passthrough benötigt.

### Voraussetzungen
```bash
sudo apt update
sudo apt install gcc binutils make mtools qemu-system-x86
```

### Compilation & Start
```bash
make clean && make run
```
`make run` aktualisiert Bootloader, Kernel und Systemprogramme in `os.img`, baut aber nicht mehr das Root-Dateisystem neu auf. Bei aelteren Images wird die interne Overlay-Datei ergaenzt; persoenliche Dateien und Konfigurationen bleiben erhalten. `make reset-disk` loescht die Images und erstellt sie beim naechsten Start neu; dabei gehen dort gespeicherte Daten verloren.
*Das Makefile baut automatisch die `velolibc.a`, kompiliert die Ring-3-Apps (`EXPLORER.BIN`) und startet QEMU mit aktivierter KVM-Hardwarebeschleunigung (`-cpu host`).*
