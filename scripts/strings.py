#!/usr/bin/env python3
"""Writes platform/common/strings.c from the table below.

English is the key. Add a row here when a host shows new text, then run this script.
Columns: English, Spanish (Spain), French, German, Chinese (Simplified).
"""
import json, os

ROWS = [
 # Menu
 ("Capture Area or Window", "Capturar área o ventana", "Capturer une zone ou une fenêtre", "Bereich oder Fenster aufnehmen", "截取区域或窗口"),
 ("Capture Whole Screen", "Capturar pantalla completa", "Capturer tout l’écran", "Ganzen Bildschirm aufnehmen", "截取整个屏幕"),
 ("Allow Screen Recording…", "Permitir grabación de pantalla…", "Autoriser l’enregistrement de l’écran…", "Bildschirmaufnahme erlauben …", "允许屏幕录制…"),
 ("Open Folder", "Abrir carpeta", "Ouvrir le dossier", "Ordner öffnen", "打开文件夹"),
 ("Settings…", "Ajustes…", "Réglages…", "Einstellungen …", "设置…"),
 ("Quit Redeye", "Salir de Redeye", "Quitter Redeye", "Redeye beenden", "退出 Redeye"),
 ("Save Here", "Guardar aquí", "Enregistrer ici", "Hier sichern", "保存到此处"),
 ("Where should Redeye save screenshots?", "¿Dónde debe guardar Redeye las capturas?", "Où Redeye doit-il enregistrer les captures ?", "Wo soll Redeye Bildschirmfotos sichern?", "Redeye 应将截图保存到哪里？"),
 # Settings
 ("Settings", "Ajustes", "Réglages", "Einstellungen", "设置"),
 ("Redeye Settings", "Ajustes de Redeye", "Réglages de Redeye", "Redeye-Einstellungen", "Redeye 设置"),
 ("Capture", "Captura", "Capture", "Aufnahme", "截图"),
 ("Capture an area, a window or the whole screen", "Capturar un área, una ventana o toda la pantalla", "Capturer une zone, une fenêtre ou tout l’écran", "Bereich, Fenster oder ganzen Bildschirm aufnehmen", "截取区域、窗口或整个屏幕"),
 ("Show the magnifier while picking", "Mostrar la lupa al seleccionar", "Afficher la loupe pendant la sélection", "Lupe beim Auswählen anzeigen", "选择时显示放大镜"),
 ("Off: only the crosshair pointer", "Desactivado: solo el puntero en cruz", "Désactivé : seulement le pointeur en croix", "Aus: nur der Fadenkreuzzeiger", "关闭时仅显示十字光标"),
 ("Let agents capture without asking", "Permitir que los agentes capturen sin preguntar", "Laisser les agents capturer sans demander", "Agenten ohne Nachfrage aufnehmen lassen", "允许智能体不经询问直接截图"),
 ("Agent requests take the whole screen at once: no card, no picking. Still logged.", "Las peticiones de los agentes capturan toda la pantalla al momento: sin tarjeta ni selección. Se siguen registrando.", "Les demandes des agents capturent tout l’écran immédiatement : ni carte ni sélection. Elles restent consignées.", "Agentenanfragen nehmen sofort den ganzen Bildschirm auf: keine Karte, keine Auswahl. Sie werden weiterhin protokolliert.", "智能体的请求会立即截取整个屏幕：不显示卡片，也无需选择。仍会记录在日志中。"),
 ("After capture", "Después de capturar", "Après la capture", "Nach der Aufnahme", "截图后"),
 ("Copy to clipboard", "Copiar al portapapeles", "Copier dans le presse-papiers", "In die Zwischenablage kopieren", "复制到剪贴板"),
 ("Also save a file every time", "Guardar también un archivo cada vez", "Enregistrer aussi un fichier à chaque fois", "Zusätzlich jedes Mal eine Datei sichern", "每次同时保存为文件"),
 ("Choose…", "Elegir…", "Choisir…", "Auswählen …", "选择…"),
 ("Open", "Abrir", "Ouvrir", "Öffnen", "打开"),
 ("System", "Sistema", "Système", "System", "系统"),
 ("Start Redeye at login", "Abrir Redeye al iniciar sesión", "Ouvrir Redeye à l’ouverture de session", "Redeye bei der Anmeldung starten", "登录时启动 Redeye"),
 ("Show Redeye in the menu bar", "Mostrar Redeye en la barra de menús", "Afficher Redeye dans la barre des menus", "Redeye in der Menüleiste anzeigen", "在菜单栏中显示 Redeye"),
 ("When hidden, open Redeye again from your launcher to get back to Settings", "Si está oculto, vuelve a abrir Redeye desde tu lanzador para volver a Ajustes", "S’il est masqué, rouvrez Redeye depuis votre lanceur pour revenir aux Réglages", "Wenn ausgeblendet, öffne Redeye erneut über deinen Launcher, um zu den Einstellungen zu gelangen", "隐藏后，从启动器再次打开 Redeye 即可回到设置"),
 ("Screen recording is allowed", "La grabación de pantalla está permitida", "L’enregistrement de l’écran est autorisé", "Bildschirmaufnahme ist erlaubt", "已允许屏幕录制"),
 ("Screen recording is not allowed yet", "La grabación de pantalla aún no está permitida", "L’enregistrement de l’écran n’est pas encore autorisé", "Bildschirmaufnahme ist noch nicht erlaubt", "尚未允许屏幕录制"),
 ("Show Welcome Guide", "Mostrar la guía de bienvenida", "Afficher le guide de bienvenue", "Willkommenstour anzeigen", "显示欢迎指南"),
 ("Type shortcut…", "Pulsa el atajo…", "Saisissez le raccourci…", "Kurzbefehl drücken …", "按下快捷键…"),
 ("Click, then type the new shortcut", "Haz clic y pulsa el nuevo atajo", "Cliquez, puis saisissez le nouveau raccourci", "Klicken, dann den neuen Kurzbefehl drücken", "点击后按下新的快捷键"),
 ("Open System Settings", "Abrir Ajustes del Sistema", "Ouvrir Réglages Système", "Systemeinstellungen öffnen", "打开系统设置"),
 ("Welcome to Redeye", "Te damos la bienvenida a Redeye", "Bienvenue dans Redeye", "Willkommen bei Redeye", "欢迎使用 Redeye"),
 ("%u of 3", "%u de 3", "%u sur 3", "%u von 3", "第 %u 步，共 3 步"),
 # Picker
 ("Drag an area     Click a window     Space  whole screen     Esc or right click  cancel", "Arrastra un área     Haz clic en una ventana     Espacio  toda la pantalla     Esc o clic derecho  cancelar", "Faites glisser une zone     Cliquez sur une fenêtre     Espace  tout l’écran     Échap ou clic droit  annuler", "Bereich ziehen     Fenster anklicken     Leertaste  ganzer Bildschirm     Esc oder Rechtsklick  abbrechen", "拖动选择区域     点击选择窗口     空格  整个屏幕     Esc 或右键  取消"),
 # Agent request card
 ("SCREENSHOT REQUEST", "PETICIÓN DE CAPTURA", "DEMANDE DE CAPTURE", "BILDSCHIRMFOTO-ANFRAGE", "截图请求"),
 ("%@ wants to see", "%@ quiere ver", "%@ souhaite voir", "%@ möchte sehen", "%@ 想查看"),
 ("A program", "Un programa", "Un programme", "Ein Programm", "某个程序"),
 ("part of your screen (it did not say what)", "parte de tu pantalla (no ha dicho cuál)", "une partie de votre écran (sans préciser laquelle)", "einen Teil deines Bildschirms (ohne Angabe, welchen)", "你屏幕的一部分（未说明具体内容）"),
 ("Why", "Motivo", "Pourquoi", "Warum", "原因"),
 ("No reason given", "No ha dado ningún motivo", "Aucune raison donnée", "Kein Grund angegeben", "未说明原因"),
 ("Started by", "Iniciado por", "Lancé par", "Gestartet von", "启动自"),
 ("Folder", "Carpeta", "Dossier", "Ordner", "文件夹"),
 ("Session", "Sesión", "Session", "Sitzung", "会话"),
 ("not given", "no indicada", "non indiquée", "nicht angegeben", "未提供"),
 ("unknown", "desconocido", "inconnu", "unbekannt", "未知"),
 ("Agent, request and session are what it says. Started by and folder are what Redeye sees.", "Agente, petición y sesión son lo que dice el agente. «Iniciado por» y la carpeta son lo que ve Redeye.", "Agent, demande et session sont ce qu’il déclare. « Lancé par » et le dossier sont ce que Redeye constate.", "Agent, Anfrage und Sitzung sind seine eigenen Angaben. „Gestartet von“ und Ordner sind das, was Redeye sieht.", "智能体、请求和会话是它自己的说法；“启动自”和文件夹是 Redeye 实际看到的。"),
 ("Drag or click to share only that.  Esc to refuse.", "Arrastra o haz clic para compartir solo eso.  Esc para rechazar.", "Faites glisser ou cliquez pour ne partager que cela.  Échap pour refuser.", "Ziehen oder klicken, um nur das zu teilen.  Esc zum Ablehnen.", "拖动或点击，只分享所选内容。  按 Esc 拒绝。"),
 ("Nothing is shared until you choose below.", "No se comparte nada hasta que elijas abajo.", "Rien n’est partagé tant que vous n’avez pas choisi ci-dessous.", "Nichts wird geteilt, bis du unten wählst.", "在你做出下方选择之前，不会分享任何内容。"),
 # Corner preview
 ("Save", "Guardar", "Enregistrer", "Sichern", "保存"),
 ("Show in Folder", "Mostrar en la carpeta", "Afficher dans le dossier", "Im Ordner zeigen", "在文件夹中显示"),
 ("Mark Up", "Anotar", "Annoter", "Markieren", "标注"),
 ("Close", "Cerrar", "Fermer", "Schließen", "关闭"),
 ("Cancel", "Cancelar", "Annuler", "Abbrechen", "取消"),
 ("Share with Agent", "Compartir con el agente", "Partager avec l’agent", "Mit Agent teilen", "分享给智能体"),
 ("Close the preview. The shot stays on the clipboard.", "Cierra la vista previa. La captura sigue en el portapapeles.", "Ferme l’aperçu. La capture reste dans le presse-papiers.", "Schließt die Vorschau. Das Bildschirmfoto bleibt in der Zwischenablage.", "关闭预览。截图仍保留在剪贴板中。"),
 # Welcome guide (the text comes from src/onboarding.blood)
 ("Screenshots, without accounts", "Capturas de pantalla, sin cuentas", "Des captures d’écran, sans compte", "Bildschirmfotos, ohne Konto", "截图，无需账号"),
 ("Press ⌘⇧2 anywhere. The screen freezes: drag an area, click a window, or press Space for the whole screen. The shot is on your clipboard at once.\n\nNo sign-in and no cloud: Redeye lives in the menu bar and your shots stay on this computer.",
  "Pulsa ⌘⇧2 en cualquier parte. La pantalla se congela: arrastra un área, haz clic en una ventana o pulsa Espacio para toda la pantalla. La captura queda en el portapapeles al instante.\n\nSin registro y sin nube: Redeye vive en la barra de menús y tus capturas se quedan en este ordenador.",
  "Appuyez sur ⌘⇧2 n’importe où. L’écran se fige : faites glisser une zone, cliquez sur une fenêtre ou appuyez sur Espace pour tout l’écran. La capture est aussitôt dans le presse-papiers.\n\nNi inscription ni cloud : Redeye vit dans la barre des menus et vos captures restent sur cet ordinateur.",
  "Drücke ⌘⇧2, egal wo. Der Bildschirm friert ein: Ziehe einen Bereich auf, klicke ein Fenster an oder drücke die Leertaste für den ganzen Bildschirm. Das Bildschirmfoto liegt sofort in der Zwischenablage.\n\nKeine Anmeldung, keine Cloud: Redeye sitzt in der Menüleiste und deine Bildschirmfotos bleiben auf diesem Computer.",
  "在任意位置按下 ⌘⇧2，屏幕会定格：拖动选择区域、点击窗口，或按空格截取整个屏幕。截图会立即复制到剪贴板。\n\n无需登录，也没有云端：Redeye 常驻菜单栏，截图只保存在这台电脑上。"),
 ("Continue", "Continuar", "Continuer", "Weiter", "继续"),
 ("Allow screen recording", "Permite la grabación de pantalla", "Autorisez l’enregistrement de l’écran", "Bildschirmaufnahme erlauben", "允许屏幕录制"),
 ("macOS only lets apps you approve see the screen, so Redeye has to ask once.\n\nRedeye looks at the screen only when you take a shot. Nothing is recorded in the background and nothing leaves this Mac.",
  "macOS solo deja ver la pantalla a las apps que tú apruebas, así que Redeye tiene que pedirlo una vez.\n\nRedeye solo mira la pantalla cuando haces una captura. No se graba nada en segundo plano y nada sale de este Mac.",
  "macOS ne laisse voir l’écran qu’aux apps que vous approuvez : Redeye doit donc le demander une fois.\n\nRedeye ne regarde l’écran que lorsque vous faites une capture. Rien n’est enregistré en arrière-plan et rien ne quitte ce Mac.",
  "macOS lässt nur Apps auf den Bildschirm schauen, denen du es erlaubst. Deshalb muss Redeye einmal fragen.\n\nRedeye sieht den Bildschirm nur an, wenn du ein Bildschirmfoto machst. Im Hintergrund wird nichts aufgezeichnet und nichts verlässt diesen Mac.",
  "macOS 只允许你批准的应用查看屏幕，所以 Redeye 需要询问一次。\n\nRedeye 只在你截图时查看屏幕。不会在后台录制，任何内容都不会离开这台 Mac。"),
 ("Allow Screen Recording", "Permitir grabación de pantalla", "Autoriser l’enregistrement de l’écran", "Bildschirmaufnahme erlauben", "允许屏幕录制"),
 ("Turn on Redeye in System Settings", "Activa Redeye en Ajustes del Sistema", "Activez Redeye dans Réglages Système", "Redeye in den Systemeinstellungen einschalten", "在系统设置中开启 Redeye"),
 ("In Privacy & Security, open Screen & System Audio Recording and switch Redeye on.\n\nmacOS applies the change when Redeye restarts. This window reopens where you left off.\n\nAlready on, and still asked? Switch it off and on again: macOS is remembering an older copy of Redeye.",
  "En Privacidad y seguridad, abre Grabación de pantalla y audio del sistema y activa Redeye.\n\nmacOS aplica el cambio cuando Redeye se reinicia. Esta ventana se vuelve a abrir donde lo dejaste.\n\n¿Ya está activado y te lo sigue pidiendo? Desactívalo y vuelve a activarlo: macOS recuerda una copia anterior de Redeye.",
  "Dans Confidentialité et sécurité, ouvrez Enregistrement de l’écran et de l’audio système et activez Redeye.\n\nmacOS applique le changement au redémarrage de Redeye. Cette fenêtre se rouvre là où vous vous êtes arrêté.\n\nDéjà activé, et la demande revient ? Désactivez-le puis réactivez-le : macOS se souvient d’une ancienne copie de Redeye.",
  "Öffne unter „Datenschutz & Sicherheit“ den Punkt „Bildschirm- & Systemaudioaufnahme“ und schalte Redeye ein.\n\nmacOS übernimmt die Änderung, wenn Redeye neu startet. Dieses Fenster öffnet sich wieder an derselben Stelle.\n\nSchon eingeschaltet und trotzdem gefragt? Schalte es aus und wieder ein: macOS merkt sich eine ältere Kopie von Redeye.",
  "在“隐私与安全性”中打开“录屏与系统录音”，然后开启 Redeye。\n\nmacOS 会在 Redeye 重新启动后应用更改。此窗口会回到你离开时的位置。\n\n已经开启却仍被询问？请关闭后再重新开启：macOS 记住的是旧版本的 Redeye。"),
 ("Quit and Reopen", "Salir y volver a abrir", "Quitter et rouvrir", "Beenden und erneut öffnen", "退出并重新打开"),
 ("You are set", "Todo listo", "Tout est prêt", "Alles bereit", "一切就绪"),
 ("⌘⇧2 captures from anywhere. Esc or a right click cancels.\n\nThe menu bar item has the rest: where shots are saved, and whether they are copied.",
  "⌘⇧2 captura desde cualquier parte. Esc o un clic derecho cancelan.\n\nEl resto está en el icono de la barra de menús: dónde se guardan las capturas y si se copian.",
  "⌘⇧2 capture depuis n’importe où. Échap ou un clic droit annule.\n\nLe reste se trouve dans l’icône de la barre des menus : où les captures sont enregistrées et si elles sont copiées.",
  "⌘⇧2 nimmt von überall auf. Esc oder ein Rechtsklick bricht ab.\n\nAlles Weitere findest du im Symbol in der Menüleiste: wo Bildschirmfotos gesichert und ob sie kopiert werden.",
  "⌘⇧2 可在任意位置截图。按 Esc 或点击右键取消。\n\n其余设置都在菜单栏图标中：截图保存在哪里，以及是否复制。"),
 ("Try a Capture", "Probar una captura", "Essayer une capture", "Aufnahme ausprobieren", "试一次截图"),
 ("Done", "Hecho", "Terminé", "Fertig", "完成"),
 # Linux (Wayland): the key belongs to the compositor and Redeye sits in the tray
 ("Press your Redeye key anywhere. The screen freezes: drag an area, click a window, or press Space for the whole screen. The shot is on your clipboard at once.\n\nNo sign-in and no cloud: Redeye lives in the tray and your shots stay on this computer.",
  "Pulsa tu tecla de Redeye en cualquier parte. La pantalla se congela: arrastra un área, haz clic en una ventana o pulsa Espacio para toda la pantalla. La captura queda en el portapapeles al instante.\n\nSin registro y sin nube: Redeye vive en la bandeja del sistema y tus capturas se quedan en este ordenador.",
  "Appuyez sur votre touche Redeye n’importe où. L’écran se fige : faites glisser une zone, cliquez sur une fenêtre ou appuyez sur Espace pour tout l’écran. La capture est aussitôt dans le presse-papiers.\n\nNi inscription ni cloud : Redeye vit dans la zone de notification et vos captures restent sur cet ordinateur.",
  "Drücke deine Redeye-Taste, egal wo. Der Bildschirm friert ein: Ziehe einen Bereich auf, klicke ein Fenster an oder drücke die Leertaste für den ganzen Bildschirm. Das Bildschirmfoto liegt sofort in der Zwischenablage.\n\nKeine Anmeldung, keine Cloud: Redeye sitzt im Infobereich und deine Bildschirmfotos bleiben auf diesem Computer.",
  "在任意位置按下你的 Redeye 快捷键，屏幕会定格：拖动选择区域、点击窗口，或按空格截取整个屏幕。截图会立即复制到剪贴板。\n\n无需登录，也没有云端：Redeye 常驻系统托盘，截图只保存在这台电脑上。"),
 ("Your Redeye key captures from anywhere. Esc or a right click cancels.\n\nThe tray item has the rest: where shots are saved, and whether they are copied.",
  "Tu tecla de Redeye captura desde cualquier parte. Esc o un clic derecho cancelan.\n\nEl resto está en el icono de la bandeja del sistema: dónde se guardan las capturas y si se copian.",
  "Votre touche Redeye capture depuis n’importe où. Échap ou un clic droit annule.\n\nLe reste se trouve dans l’icône de la zone de notification : où les captures sont enregistrées et si elles sont copiées.",
  "Deine Redeye-Taste nimmt von überall auf. Esc oder ein Rechtsklick bricht ab.\n\nAlles Weitere findest du im Symbol im Infobereich: wo Bildschirmfotos gesichert und ob sie kopiert werden.",
  "你的 Redeye 快捷键可在任意位置截图。按 Esc 或点击右键取消。\n\n其余设置都在系统托盘图标中：截图保存在哪里，以及是否复制。"),
 ("For a key, add this line to %s:", "Para asignar una tecla, añade esta línea a %s:", "Pour une touche, ajoutez cette ligne à %s :", "Für eine Taste füge diese Zeile in %s ein:", "要设置快捷键，请将这一行添加到 %s："),
 ("Your compositor owns global keys. For a key, add this line to %s:", "Las teclas globales las gestiona tu compositor. Para asignar una, añade esta línea a %s:", "Les touches globales appartiennent à votre compositeur. Pour en définir une, ajoutez cette ligne à %s :", "Globale Tasten gehören deinem Compositor. Für eine Taste füge diese Zeile in %s ein:", "全局快捷键由你的合成器管理。要设置快捷键，请将这一行添加到 %s："),
 ("your compositor's config, as the command for a key", "la configuración de tu compositor, como orden de una tecla", "la configuration de votre compositeur, comme commande d’une touche", "die Konfiguration deines Compositors, als Befehl für eine Taste", "合成器的配置中，作为某个按键的命令"),
 ("Copy", "Copiar", "Copier", "Kopieren", "复制"),
 ("Copied", "Copiado", "Copié", "Kopiert", "已复制"),
 ("Show Redeye in the tray", "Mostrar Redeye en la bandeja del sistema", "Afficher Redeye dans la zone de notification", "Redeye im Infobereich anzeigen", "在系统托盘中显示 Redeye"),
 ("%d of 2", "%d de 2", "%d sur 2", "%d von 2", "第 %d 步，共 2 步"),
 ("Screen recording is not allowed", "La grabación de pantalla no está permitida", "L’enregistrement de l’écran n’est pas autorisé", "Bildschirmaufnahme ist nicht erlaubt", "未允许屏幕录制"),
 ("Capture failed", "No se ha podido capturar", "La capture a échoué", "Aufnahme fehlgeschlagen", "截图失败"),
 ("Could not save to %s", "No se ha podido guardar en %s", "Impossible d’enregistrer dans %s", "Sichern in %s nicht möglich", "无法保存到 %s"),
 # Short messages
 ("Allow screen recording, then try again", "Permite la grabación de pantalla y vuelve a intentarlo", "Autorisez l’enregistrement de l’écran, puis réessayez", "Erlaube die Bildschirmaufnahme und versuche es erneut", "请先允许屏幕录制，然后重试"),
 ("Start at login needs the app bundle", "Abrir al iniciar sesión necesita la app instalada", "L’ouverture à la session nécessite l’app installée", "Der Start bei der Anmeldung benötigt die installierte App", "登录时启动需要已安装的应用"),
 ("Press Space for the whole screen", "Pulsa Espacio para toda la pantalla", "Appuyez sur Espace pour tout l’écran", "Leertaste drücken für den ganzen Bildschirm", "按空格键截取整个屏幕"),
 ("Scrolling capture is already running", "Ya hay una captura con desplazamiento en curso", "Une capture défilante est déjà en cours", "Eine Scrollaufnahme läuft bereits", "滚动截图正在进行中"),
 ("Another capture is already open", "Ya hay otra captura abierta", "Une autre capture est déjà ouverte", "Eine andere Aufnahme ist bereits geöffnet", "已有另一个截图正在进行"),
 ("That area is too small to scroll", "Esa zona es demasiado pequeña para desplazarse", "Cette zone est trop petite pour défiler", "Dieser Bereich ist zu klein zum Scrollen", "该区域太小，无法滚动"),
 ("Scrolling capture could not start", "No se ha podido iniciar la captura con desplazamiento", "La capture défilante n’a pas pu démarrer", "Die Scrollaufnahme konnte nicht gestartet werden", "无法开始滚动截图"),
 ("The clipboard refused the image", "El portapapeles ha rechazado la imagen", "Le presse-papiers a refusé l’image", "Die Zwischenablage hat das Bild abgelehnt", "剪贴板拒绝了该图片"),
 ("The image could not be encoded", "No se ha podido codificar la imagen", "L’image n’a pas pu être encodée", "Das Bild konnte nicht kodiert werden", "无法编码该图片"),
 ("There is no picture on the clipboard", "No hay ninguna imagen en el portapapeles", "Il n’y a pas d’image dans le presse-papiers", "In der Zwischenablage ist kein Bild", "剪贴板中没有图片"),
 ("That is not a picture Redeye can open", "Redeye no puede abrir esa imagen", "Redeye ne peut pas ouvrir cette image", "Redeye kann dieses Bild nicht öffnen", "Redeye 无法打开该图片"),
 ("That shot is gone", "Esa captura ya no existe", "Cette capture n’existe plus", "Diese Aufnahme gibt es nicht mehr", "该截图已不存在"),
 ("Saved", "Guardado", "Enregistré", "Gesichert", "已保存"),
 ("That shortcut is taken", "Ese atajo ya está en uso", "Ce raccourci est déjà utilisé", "Dieser Kurzbefehl ist bereits vergeben", "该快捷键已被占用"),
 (", copied", ", copiado", ", copié", ", kopiert", "，已复制"),
 (", saved", ", guardado", ", enregistré", ", gesichert", "，已保存"),
 # Windows wording
 ("Start Redeye when I sign in", "Abrir Redeye al iniciar sesión", "Ouvrir Redeye à l’ouverture de session", "Redeye bei der Anmeldung starten", "登录时启动 Redeye"),
 ("Show the Redeye icon by the clock", "Mostrar el icono de Redeye junto al reloj", "Afficher l’icône Redeye près de l’horloge", "Redeye-Symbol neben der Uhr anzeigen", "在时钟旁显示 Redeye 图标"),
 ("Capture shortcut", "Atajo de captura", "Raccourci de capture", "Kurzbefehl für Aufnahmen", "截图快捷键"),
 ("Press the new shortcut…", "Pulsa el nuevo atajo…", "Appuyez sur le nouveau raccourci…", "Neuen Kurzbefehl drücken …", "按下新的快捷键…"),
 ("Ctrl+", "Ctrl+", "Ctrl+", "Strg+", "Ctrl+"),
 ("Shift+", "Mayús+", "Maj+", "Umschalt+", "Shift+"),
 ("Press {keys} anywhere. The screen freezes: drag an area, click a window, or press Space for the whole screen. The shot is on your clipboard at once.\n\nNo sign-in and no cloud: Redeye lives in the notification area, by the clock, and your shots stay on this computer.", "Pulsa {keys} en cualquier parte. La pantalla se congela: arrastra un área, haz clic en una ventana o pulsa Espacio para toda la pantalla. La captura queda en el portapapeles al instante.\n\nSin registro y sin nube: Redeye vive en el área de notificación, junto al reloj, y tus capturas se quedan en este ordenador.", "Appuyez sur {keys} n’importe où. L’écran se fige : faites glisser une zone, cliquez sur une fenêtre ou appuyez sur Espace pour tout l’écran. La capture est aussitôt dans le presse-papiers.\n\nNi inscription ni cloud : Redeye vit dans la zone de notification, près de l’horloge, et vos captures restent sur cet ordinateur.", "Drücke {keys}, egal wo. Der Bildschirm friert ein: Ziehe einen Bereich auf, klicke ein Fenster an oder drücke die Leertaste für den ganzen Bildschirm. Das Bildschirmfoto liegt sofort in der Zwischenablage.\n\nKeine Anmeldung, keine Cloud: Redeye sitzt im Infobereich neben der Uhr und deine Bildschirmfotos bleiben auf diesem Computer.", "在任意位置按下 {keys}，屏幕会定格：拖动选择区域、点击窗口，或按空格截取整个屏幕。截图会立即复制到剪贴板。\n\n无需登录，也没有云端：Redeye 常驻时钟旁的通知区域，截图只保存在这台电脑上。"),
 ("{keys} captures from anywhere. Esc or a right click cancels.\n\nThe Redeye icon by the clock has the rest: where shots are saved, and whether they are copied.", "{keys} captura desde cualquier parte. Esc o un clic derecho cancelan.\n\nEl resto está en el icono de Redeye junto al reloj: dónde se guardan las capturas y si se copian.", "{keys} capture depuis n’importe où. Échap ou un clic droit annule.\n\nLe reste se trouve dans l’icône Redeye près de l’horloge : où les captures sont enregistrées et si elles sont copiées.", "{keys} nimmt von überall auf. Esc oder ein Rechtsklick bricht ab.\n\nAlles Weitere findest du im Redeye-Symbol neben der Uhr: wo Bildschirmfotos gesichert und ob sie kopiert werden.", "{keys} 可在任意位置截图。按 Esc 或点击右键取消。\n\n其余设置都在时钟旁的 Redeye 图标中：截图保存在哪里，以及是否复制。"),
 ("Could not save to ", "No se pudo guardar en ", "Impossible d’enregistrer dans ", "Sichern nicht möglich in ", "无法保存到 "),
 # Updates
 ("Check for Updates…", "Buscar actualizaciones…", "Rechercher les mises à jour…", "Nach Updates suchen …", "检查更新…"),
 ("Redeye is up to date", "Redeye está al día", "Redeye est à jour", "Redeye ist auf dem neuesten Stand", "Redeye 已是最新版本"),
 ("Updating Redeye", "Actualizando Redeye", "Mise à jour de Redeye", "Redeye wird aktualisiert", "正在更新 Redeye"),
 ("Could not check for updates", "No se pudo buscar actualizaciones", "Impossible de rechercher les mises à jour", "Suche nach Updates nicht möglich", "无法检查更新"),
 ("The update could not be installed", "No se pudo instalar la actualización", "Impossible d’installer la mise à jour", "Das Update konnte nicht installiert werden", "无法安装更新"),
 ("This copy does not update itself", "Esta copia no se actualiza sola", "Cette copie ne se met pas à jour seule", "Diese Kopie aktualisiert sich nicht selbst", "此副本不会自动更新"),
 ("Update automatically", "Actualizar automáticamente", "Mettre à jour automatiquement", "Automatisch aktualisieren", "自动更新"),
 ("Off: only when you choose Check for Updates", "Desactivado: solo cuando elijas Buscar actualizaciones", "Désactivé : seulement quand vous choisissez Rechercher les mises à jour", "Aus: nur wenn du „Nach Updates suchen“ wählst", "关闭：仅在选择“检查更新”时更新"),
 # Linux desktops that hand out shortcuts and share the screen (GNOME, KDE Plasma)
 ("Not set", "Sin asignar", "Non défini", "Nicht festgelegt", "未设置"),
 ("Change…", "Cambiar…", "Modifier…", "Ändern …", "更改…"),
 ("Set Shortcut…", "Asignar atajo…", "Définir le raccourci…", "Kurzbefehl festlegen …", "设置快捷键…"),
 ("This shortcut captures from anywhere. Your desktop keeps it and asks you before it changes.", "Este atajo captura desde cualquier sitio. Lo guarda tu escritorio, que te pregunta antes de cambiarlo.", "Ce raccourci capture depuis n’importe où. Votre bureau le conserve et vous demande avant de le modifier.", "Dieser Kurzbefehl nimmt von überall auf. Dein Desktop verwaltet ihn und fragt dich, bevor er geändert wird.", "此快捷键可在任何位置截图。它由你的桌面环境保存，更改前会先询问你。"),
 ("Scrolling capture needs Redeye's GNOME extension. The switch is in Redeye's Settings.", "La captura con desplazamiento necesita la extensión de Redeye para GNOME. Se activa en los Ajustes de Redeye.", "La capture défilante nécessite l’extension GNOME de Redeye. Elle s’active dans les Réglages de Redeye.", "Die Scrollaufnahme braucht die GNOME-Erweiterung von Redeye. Der Schalter ist in den Einstellungen von Redeye.", "滚动截图需要 Redeye 的 GNOME 扩展，可在 Redeye 的设置中启用。"),
 # GNOME extension
 ("Use Redeye's GNOME extension", "Usar la extensión de Redeye para GNOME", "Utiliser l’extension GNOME de Redeye", "GNOME-Erweiterung von Redeye verwenden", "使用 Redeye 的 GNOME 扩展"),
 ("Tells Redeye which windows are open and puts its own in place: for scrolling capture, for picking a window, and for agents while there is a never list.", "Indica a Redeye qué ventanas hay abiertas y coloca las suyas en su sitio: para la captura con desplazamiento, para elegir una ventana y para los agentes cuando hay una lista de exclusión.", "Indique à Redeye quelles fenêtres sont ouvertes et met les siennes en place : pour la capture défilante, pour choisir une fenêtre et pour les agents quand il y a une liste d’exclusion.", "Sagt Redeye, welche Fenster offen sind, und setzt die eigenen an ihren Platz: für die Scrollaufnahme, zum Auswählen eines Fensters und für Agenten, wenn es eine Ausschlussliste gibt.", "告诉 Redeye 有哪些窗口打开，并将它自己的窗口放到合适的位置：用于滚动截图、选择窗口，以及在设有排除列表时供智能体使用。"),
 ("On. Scrolling capture, picking a window and the never list work.", "Activada. Funcionan la captura con desplazamiento, la selección de ventanas y la lista de exclusión.", "Activée. La capture défilante, le choix d’une fenêtre et la liste d’exclusion fonctionnent.", "An. Scrollaufnahme, Fensterauswahl und Ausschlussliste funktionieren.", "已启用。滚动截图、选择窗口和排除列表均可使用。"),
 ("Log out and back in to finish.", "Cierra la sesión y vuelve a entrar para terminar.", "Fermez la session puis rouvrez-la pour terminer.", "Zum Abschließen ab- und wieder anmelden.", "注销并重新登录即可完成。"),
 ("GNOME still runs the extension of another Redeye version. Log out and back in to change that.", "GNOME sigue usando la extensión de otra versión de Redeye. Cierra la sesión y vuelve a entrar para cambiarlo.", "GNOME utilise encore l’extension d’une autre version de Redeye. Fermez la session puis rouvrez-la pour changer cela.", "GNOME verwendet noch die Erweiterung einer anderen Redeye-Version. Zum Wechseln ab- und wieder anmelden.", "GNOME 仍在运行另一个 Redeye 版本的扩展。注销并重新登录即可更换。"),
 ("Extensions are turned off in GNOME. Turn them on in its Extensions app first.", "Las extensiones están desactivadas en GNOME. Actívalas primero en su aplicación Extensiones.", "Les extensions sont désactivées dans GNOME. Activez-les d’abord dans son application Extensions.", "Erweiterungen sind in GNOME ausgeschaltet. Schalte sie zuerst in der App „Erweiterungen“ ein.", "GNOME 中的扩展已关闭。请先在其“扩展”应用中开启。"),
 ("Not made for this version of GNOME yet.", "Aún no está hecha para esta versión de GNOME.", "Pas encore conçue pour cette version de GNOME.", "Noch nicht für diese GNOME-Version gemacht.", "尚不支持此版本的 GNOME。"),
 ("The GNOME extension could not be installed", "No se ha podido instalar la extensión para GNOME", "L’extension GNOME n’a pas pu être installée", "Die GNOME-Erweiterung konnte nicht installiert werden", "无法安装 GNOME 扩展"),
 ("Scrolling capture does not work on this desktop: it lets no app place its windows beside the area", "La captura con desplazamiento no funciona en este escritorio: no permite que ninguna aplicación coloque sus ventanas junto al área", "La capture défilante ne fonctionne pas sur ce bureau : il ne laisse aucune application placer ses fenêtres à côté de la zone", "Die Scrollaufnahme funktioniert auf diesem Desktop nicht: Er lässt keine App ihre Fenster neben dem Bereich platzieren", "滚动截图无法在此桌面环境中使用：它不允许应用将窗口放在所选区域旁边"),
 ("Scrolling capture needs a desktop that can share the screen (the ScreenCast portal)", "La captura con desplazamiento necesita un escritorio que pueda compartir la pantalla (el portal ScreenCast)", "La capture défilante nécessite un bureau capable de partager l’écran (le portail ScreenCast)", "Die Scrollaufnahme braucht einen Desktop, der den Bildschirm freigeben kann (das ScreenCast-Portal)", "滚动截图需要能够共享屏幕的桌面环境（ScreenCast 门户）"),
 ("Scrolling capture needs PipeWire (libpipewire-0.3) on this desktop", "La captura con desplazamiento necesita PipeWire (libpipewire-0.3) en este escritorio", "La capture défilante nécessite PipeWire (libpipewire-0.3) sur ce bureau", "Die Scrollaufnahme braucht auf diesem Desktop PipeWire (libpipewire-0.3)", "在此桌面环境中，滚动截图需要 PipeWire (libpipewire-0.3)"),
 ("The screen was not shared, so there is nothing to scroll", "No se ha compartido la pantalla, así que no hay nada que desplazar", "L’écran n’a pas été partagé : il n’y a rien à faire défiler", "Der Bildschirm wurde nicht freigegeben, daher gibt es nichts zu scrollen", "屏幕未共享，因此没有可滚动的内容"),
 ("The desktop did not share the screen", "El escritorio no ha compartido la pantalla", "Le bureau n’a pas partagé l’écran", "Der Desktop hat den Bildschirm nicht freigegeben", "桌面环境未共享屏幕"),
 ("Another display was shared than the one you picked", "Se ha compartido una pantalla distinta de la que elegiste", "L’écran partagé n’est pas celui que vous avez choisi", "Es wurde ein anderer Bildschirm freigegeben als der ausgewählte", "共享的显示器不是你选择的那一个"),
 ("The desktop shared the screen but sent no picture", "El escritorio ha compartido la pantalla, pero no ha enviado ninguna imagen", "Le bureau a partagé l’écran mais n’a envoyé aucune image", "Der Desktop hat den Bildschirm freigegeben, aber kein Bild gesendet", "桌面环境已共享屏幕，但没有发送图像"),
 ("Your desktop did not allow the screenshot", "Tu escritorio no ha permitido la captura", "Votre bureau n’a pas autorisé la capture", "Dein Desktop hat das Bildschirmfoto nicht erlaubt", "你的桌面环境不允许截图"),
 # History, mark-up and scrolling capture
 ("Screenshot History", "Historial de capturas", "Historique des captures", "Bildschirmfoto-Verlauf", "截图历史"),
 ("Scrolling Capture", "Captura con desplazamiento", "Capture défilante", "Scrollaufnahme", "滚动截图"),
 ("Keep the last 20 screenshots", "Conservar las últimas 20 capturas", "Conserver les 20 dernières captures", "Die letzten 20 Bildschirmfotos behalten", "保留最近 20 张截图"),
 ("On this computer only, for Screenshot History. Turning it off deletes them.", "Solo en este ordenador, para el historial de capturas. Al desactivarlo se borran.", "Sur cet ordinateur uniquement, pour l’historique des captures. La désactivation les supprime.", "Nur auf diesem Computer, für den Bildschirmfoto-Verlauf. Beim Ausschalten werden sie gelöscht.", "仅保存在这台电脑上，用于截图历史。关闭后会将其删除。"),
 ("No screenshots yet", "Aún no hay capturas", "Aucune capture pour l’instant", "Noch keine Bildschirmfotos", "还没有截图"),
 ("Delete", "Eliminar", "Supprimer", "Löschen", "删除"),
 ("Select", "Seleccionar", "Sélection", "Auswählen", "选择"),
 ("Arrow", "Flecha", "Flèche", "Pfeil", "箭头"),
 ("Text", "Texto", "Texte", "Text", "文字"),
 ("Box", "Recuadro", "Cadre", "Rahmen", "方框"),
 ("Highlight", "Resaltar", "Surligner", "Markieren", "高亮"),
 ("Pixelate", "Pixelar", "Pixeliser", "Verpixeln", "马赛克"),
 ("Step", "Paso", "Étape", "Schritt", "步骤"),
 ("Crop", "Recortar", "Recadrer", "Zuschneiden", "裁剪"),
 ("Undo", "Deshacer", "Annuler", "Widerrufen", "撤销"),
 ("Redo", "Rehacer", "Rétablir", "Wiederholen", "重做"),
 ("Close again to discard your marks", "Cierra otra vez para descartar las anotaciones", "Fermez à nouveau pour abandonner vos annotations", "Zum Verwerfen erneut schließen", "再次关闭即放弃标注"),
 ("Press Esc again to discard your marks", "Pulsa Esc otra vez para descartar las anotaciones", "Appuyez encore sur Échap pour abandonner vos annotations", "Zum Verwerfen erneut Esc drücken", "再按一次 Esc 即放弃标注"),
 ("Scrolling Capture: drag over the part that scrolls", "Captura con desplazamiento: arrastra sobre la parte que se desplaza", "Capture défilante : tracez la zone qui défile", "Scrollaufnahme: Ziehe über den Teil, der scrollt", "滚动截图：拖动选择可滚动的区域"),
 ("Scroll slowly through the area", "Desplázate despacio por el área", "Faites défiler la zone lentement", "Langsam durch den Bereich scrollen", "在区域内缓慢滚动"),
 ("Too fast: scroll back a little", "Demasiado rápido: retrocede un poco", "Trop vite : revenez un peu en arrière", "Zu schnell: etwas zurückscrollen", "太快了：请往回滚动一点"),
]

def c(s): return json.dumps(s, ensure_ascii=False)

seen = set()
for r in ROWS:
    assert len(r) == 5, r[0]
    assert r[0] not in seen, "twice: " + r[0]
    seen.add(r[0])

out = '''// Generated by scripts/strings.py. Do not edit by hand: change the table there and run it.
//
// The text Redeye shows, in each language it speaks. English is the key: redeye_tr("Save")
// gives the word in the current language, or the English when there is no translation.
// Shared by the macOS, Linux and Windows hosts.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#elif defined(_WIN32)
#include <windows.h>
#endif

enum { L_EN, L_ES, L_FR, L_DE, L_ZH, L_COUNT };
static const char *const CODES[L_COUNT] = { "en", "es", "fr", "de", "zh" };
static int g_lang = L_EN;

static const char *const TABLE[][L_COUNT] = {
'''
for r in ROWS:
    out += "    { " + ", ".join(c(x) for x in r) + " },\n"
out += '''};

static int lang_of(const char *code) {
    if (!code || !code[0]) return -1;
    for (int i = 0; i < L_COUNT; i++)
        if ((code[0] | 32) == CODES[i][0] && (code[1] | 32) == CODES[i][1]) return i;
    return -1;
}

// The language the system is set to, as a code such as "es-ES" or "de_DE.UTF-8".
static void system_language(char *out, size_t cap) {
    out[0] = 0;
#if defined(__APPLE__)
    CFArrayRef langs = CFLocaleCopyPreferredLanguages();
    if (langs) {
        if (CFArrayGetCount(langs) > 0)
            CFStringGetCString((CFStringRef)CFArrayGetValueAtIndex(langs, 0), out, (CFIndex)cap, kCFStringEncodingUTF8);
        CFRelease(langs);
    }
#elif defined(_WIN32)
    wchar_t w[LOCALE_NAME_MAX_LENGTH];
    if (GetUserDefaultLocaleName(w, LOCALE_NAME_MAX_LENGTH) > 0)
        WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
#else
    const char *names[] = { "LC_ALL", "LC_MESSAGES", "LANG" };
    for (int i = 0; i < 3 && !out[0]; i++) {
        const char *v = getenv(names[i]);
        if (v && v[0]) { strncpy(out, v, cap - 1); out[cap - 1] = 0; }
    }
#endif
}

// Chooses the language: the system's when Redeye speaks it, else English. `code` is unused
// by the app (there is no setting). REDEYE_LANG overrides (for testing).
void redeye_lang_init(const uint8_t *code, size_t n) {
    char buf[64] = {0};
    const char *env = getenv("REDEYE_LANG");
    int l = lang_of(env);
    if (l < 0 && n >= 2 && n < sizeof buf) { memcpy(buf, code, n); buf[n] = 0; l = lang_of(buf); }
    if (l < 0) { system_language(buf, sizeof buf); l = lang_of(buf); }
    g_lang = l < 0 ? L_EN : l;
}

// The current language's two-letter code.
const char *redeye_lang(void) { return CODES[g_lang]; }

const char *redeye_tr(const char *english) {
    if (g_lang == L_EN || !english) return english;
    for (size_t i = 0; i < sizeof TABLE / sizeof TABLE[0]; i++)
        if (strcmp(TABLE[i][L_EN], english) == 0) return TABLE[i][g_lang];
    return english;
}
'''
path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "platform", "common", "strings.c")
open(path, "w").write(out)
print("wrote platform/common/strings.c:", len(ROWS), "strings")
