# Regeln für KI-Agenten (Code-Repository)

Dieses Repository ist **öffentlich**. Es wird von Noah sowie von zwei KI-Agenten bearbeitet: Claude (Cloud-Sitzungen über GitHub) und Gemini in der Antigravity-IDE (lokal unter `C:\nilm\distributed-nilm-sensor`). Diese Datei gilt für beide. `CLAUDE.md` und `GEMINI.md` verweisen nur hierher.

## 0. Zuerst lesen

1. Liegt daneben das private Arbeits-Repo (`../nilm-bachelorarbeit/AGENTS.md`), **zuerst dessen `AGENTS.md` lesen und befolgen**. Dort stehen Aufgabenbrett, Journal, Projektstand und Umsetzungsplan. Ohne Zugriff darauf nur an klar abgegrenzten Code-Aufgaben arbeiten und das im Pull Request vermerken.
2. `docs/UMSETZUNGSSTAND.md` lesen: was erledigt ist, mit Beleg.
3. Für Pins und Takte: `firmware/sensor/boards/hm/sensoreinheit_rev15/`. Die Board-Definition ist die eine Quelle für die Pinbelegung der Platine.

## 1. Zweige und Zusammenführen

- **Nie direkt auf `main` arbeiten.** Eigene Zweige: `claude/<thema>` bzw. `gemini/<thema>`.
- Eine Aufgabe = ein Zweig = ein Agent. Ist ein Bereich laut Aufgabenbrett belegt (z. B. `firmware/sensor/src/acq/`), dort nichts ändern.
- Ergebnis ist ein Pull Request. **Merge nach `main` nur durch Noah.**
- Kein Force-Push auf fremde Zweige, keine umgeschriebene Historie auf `main`.
- Arbeitet ein Agent auf dem PC neben Antigravity, dann in einem eigenen Worktree innerhalb von `C:\nilm`, nie im offenen Arbeitsordner des anderen:
  ```
  git worktree add C:\nilm\wt-claude -b claude/<thema>
  ```

## 2. Commits

- Klein, beschreibend, auf Deutsch.
- Kennung des Agenten in der Commit-Nachricht. Claude hängt seine Zeilen automatisch an; Gemini schreibt die Zeile `Agent: gemini`.
- `docs/UMSETZUNGSSTAND.md` nur in der Zeile der eigenen Aufgabe ändern, mit Datum und Beleg (Commit, Messung, Log).

## 3. Bauen und Testen

- Firmware: NCS-Version steht nur in `firmware/west.yml` (v3.4.2). Bauen und Flashen siehe `firmware/README.md`. Board: `sensoreinheit_rev15/nrf54lm20a/cpuapp`.
- Claude kann in der Cloud weder bauen noch flashen (keine NCS-Toolchain, kein Board). Firmware-Änderungen von Claude sind deshalb **ungebaut**, und der Pull Request sagt das. Gebaut und auf der Hardware getestet wird lokal.
- Pi-Paket: `cd pi && pip install -e .[test] && pytest`.
- Protokolländerungen immer zusammen mit den Testvektoren unter `proto/` für C und Python.
- Änderungen an der Board-Definition (`*.dts`, `*.dtsi`) nur nach ausdrücklicher Freigabe durch Noah. Neue Platinenrevision: Ordner kopieren, nicht den alten ändern.

## 4. Kennzeichnung von Aussagen

In Code-Kommentaren, Doku und Pull Requests:

- **[belegt]** mit Quelle: Datenblatt + Seite, Datei + Zeile, Commit oder Messung.
- **[Schätzung]** für abgeleitete oder überschlagene Werte.
- **[prüfen]** für Annahmen, die noch niemand geprüft hat.

Nichts aus dem Gedächtnis als belegt ausgeben.

## 5. Öffentlich heißt öffentlich

- **Keine Geheimnisse** committen: `secrets.conf`, `*.secret`, Thread-Netzwerkschlüssel, Zugangsdaten. Vorlage ist `firmware/sensor/secrets.conf.example`; `.gitignore` deckt die Dateien ab.
- **Nichts aus dem privaten Repo hierher kopieren**: Umsetzungsplan, Projektstand, Reviews, Journale, Rohfassung der Arbeit. Hier steht nur Code und technische Doku. Verweise auf das private Repo nur als Pfad, ohne Inhalt.
- Keine persönlichen Daten (Namen Dritter, E-Mail-Adressen, Messdaten aus fremden Haushalten).

## 6. Am Ende einer Sitzung

- Pull Request mit: was geändert wurde, was gebaut/getestet wurde und was nicht, offene Punkte.
- Journal-Eintrag im privaten Repo unter `agenten/journal/` (Regeln dort), mit Verweis auf Zweig und Pull Request hier.
