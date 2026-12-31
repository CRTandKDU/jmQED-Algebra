(defun jmc-move-test-lines-to-end ()
  "Move every line whose last word is \"test\" to the end of the buffer.

Lines are moved in their original order, and their text is preserved
verbatim.  Point is restored afterwards."
  (interactive)
  (save-excursion
    (let ((moved '()))
      (goto-char (point-min))
      (while (not (eobp))
        (let* ((beg  (point))
               (end  (line-end-position))
               (line (buffer-substring-no-properties beg end)))
          (if (string-match-p "\\btest[ \t]*\\'" line)
              ;; Remember it, then delete it together with its newline.
              (progn
                (push line moved)
                (delete-region beg (min (point-max) (1+ end))))
            (forward-line 1))))
      ;; Append the collected lines at the end of the buffer.
      (goto-char (point-max))
      (unless (bolp) (insert "\n"))          ; buffer may lack a final newline
      (dolist (line (nreverse moved))
        (insert line "\n")))))

(defun jmc-c-extract-declarations-to-header ()
  "Scan the current C buffer for non-static function definitions and
write their declarations into a corresponding .h buffer."
  (interactive)
  (let* ((source-buf (current-buffer))
         (file-name (or (buffer-file-name) (buffer-name)))
         (base-name (file-name-sans-extension (file-name-nondirectory file-name)))
         (header-name (concat base-name ".h"))
         (guard-name (concat (upcase (replace-regexp-in-string "[^a-zA-Z0-9]" "_" base-name)) "_H"))
         (header-buf (get-buffer-create header-name))
         (declarations '()))

    ;; Scan the C buffer for function definitions
    (save-excursion
      (goto-char (point-min))
      (while (re-search-forward "^[a-zA-Z_][^{;]*([^{;]*)[ \t\n]*{" nil t)
        (let ((brace-pos (1- (point))))
          ;; Ensure we are at the top level (not inside a struct, function, or comment)
          (save-excursion
            (goto-char brace-pos)
            (when (and (= (car (syntax-ppss)) 0)
                       (not (nth 4 (syntax-ppss))) ; not in comment
                       (not (nth 3 (syntax-ppss)))) ; not in string
              (let ((end-sig (point)))
                (c-beginning-of-statement-1)
                (let ((sig (string-trim (buffer-substring-no-properties (point) end-sig))))
                  ;; Ignore static functions, control flow keywords, and forward declarations
                  (unless (or (string-match-p "\\bstatic\\b" sig)
                              (string-match-p "\\b\\(if\\|for\\|while\\|switch\\|else\\)\\b" sig))
                    ;; Normalize internal whitespace/newlines into single spaces
                    (setq sig (replace-regexp-in-string "[ \t\n]+" " " sig))
                    (push (concat sig ";") declarations)))))))))

    ;; Populate the header buffer
    (with-current-buffer header-buf
      (erase-buffer)
      (c-mode)
      (insert (format "#ifndef %s\n#define %s\n\n" guard-name guard-name))
      (dolist (decl (nreverse declarations))
        (insert decl "\n"))
      (insert (format "\n#endif /* %s */\n" guard-name))
      (goto-char (point-min)))

    ;; Display the generated header buffer
    (switch-to-buffer-other-window header-buf)))


;; Minimal UI
(package-initialize)
(menu-bar-mode -1)
(tool-bar-mode -1)
(scroll-bar-mode -1)
(load-theme 'modus-vivendi)

;; Choose some fonts
;; (set-face-attribute 'default nil :family "Iosevka")
;; (set-face-attribute 'variable-pitch nil :family "Iosevka Aile")
;; (set-face-attribute 'org-modern-symbol nil :family "Iosevka")

;; Add frame borders and window dividers
(modify-all-frames-parameters
 '((right-divider-width . 40)
   (internal-border-width . 40)))
(dolist (face '(window-divider
                window-divider-first-pixel
                window-divider-last-pixel))
  (face-spec-reset-face face)
  (set-face-foreground face (face-attribute 'default :background)))
(set-face-background 'fringe (face-attribute 'default :background))

(setq
 ;; Edit settings
 org-auto-align-tags nil
 org-tags-column 0
 org-catch-invisible-edits 'show-and-error
 org-special-ctrl-a/e t
 org-insert-heading-respect-content t

 ;; Org styling, hide markup etc.
 org-hide-emphasis-markers t
 org-pretty-entities t
 org-agenda-tags-column 0
 org-ellipsis "…")

(global-org-modern-mode)
