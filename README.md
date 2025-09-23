# Alambic Firmware

Firmware ESP32-S3 pour la gestion d’un alambic, avec affichage **HMI** sur écran LCD 7" (SSD1963 + GT911 tactile) et intégration **LVGL v9**.

---

## 📂 Dépôt

Repo GitHub : [scude/alambic-fw](git@github.com:scude/alambic-fw.git)

---

## 🚀 Fonctionnalités actuelles

- Pilotage écran 7" 800x480 via bus parallèle i80  
- Gestion du contrôleur SSD1963 (16 bits, RGB565)  
- Intégration **LVGL v9** (affichage graphique, widgets)  
- Contrôle du rétroéclairage (ON/OFF ou PWM)  
- Pinout ESP32-S3 ↔ écran documenté  

---

## 🔧 Installation & Build

1. **Cloner le repo** :
   ```bash
   git clone git@github.com:scude/alambic-fw.git
   cd alambic-fw
   ```

2. **Compiler** avec **ESP-IDF** ou **PlatformIO** (selon ton environnement).  

3. **Flasher sur l’ESP32-S3** :
   ```bash
   idf.py flash monitor
   ```

---

## 📜 Pinout principal (ESP32-S3 ↔ LCD)

- DB0..DB15 : bus data 16 bits  
- WR : GPIO20  
- CS : GPIO48  
- DC (RS) : GPIO19  
- RST : GPIO21  
- BL (backlight) : GPIO2  

👉 Voir `ssd1963_port.c` pour le mapping complet.

---

## 🛠️ GitHub

### 1. Générer une clé SSH
```bash
ssh-keygen -t ed25519 -C "votre.email@example.com"
eval "$(ssh-agent -s)"
ssh-add ~/.ssh/id_ed25519
```

### 2. Ajouter la clé à GitHub
- Copier le contenu :
  ```bash
  cat ~/.ssh/id_ed25519.pub
  ```
- Aller dans [GitHub → Settings → SSH and GPG keys](https://github.com/settings/keys)  
- Ajouter la clé (bouton **New SSH key**)  

### 3. Cloner et tester
```bash
git clone git@github.com:scude/alambic-fw.git
cd alambic-fw
ssh -T git@github.com
```

### 4. Premier commit
```bash
git add .
git commit -m "feat: COMMENTAIRE"
git push -u origin main
```

---

## ⚠️ Problème d’email privé (GH007)

Si GitHub refuse un push avec l’erreur :

```
remote: error: GH007: Your push would publish a private email address.
```

👉 Utiliser l’email **noreply** fourni par GitHub (ex: `12345678+username@users.noreply.github.com`) :

```bash
git config --global user.email "12345678+username@users.noreply.github.com"
git commit --amend --reset-author --no-edit
git push -u origin main --force
```

---
