Var ChooseServer
Var ChooseAutostart
Var ChooseGamepad
Var ChooseDisplay
Var ChooseServerConnect
Var ChooseClient
Var ChooseClientConnect

!macro BundleCheck HANDLE X Y WIDTH LABEL SECTION
  ${NSD_CreateCheckbox} ${X} ${Y} ${WIDTH} 13u "${LABEL}"
  Pop ${HANDLE}
  ${If} ${SectionIsSelected} ${SECTION}
    ${NSD_Check} ${HANDLE}
  ${EndIf}
!macroend

!macro BundleStore HANDLE SECTION PARENT
  ${NSD_GetState} ${HANDLE} $0
  ${If} $0 == ${BST_CHECKED}
  ${AndIf} ${SectionIsSelected} ${PARENT}
    !insertmacro SelectSection ${SECTION}
  ${Else}
    !insertmacro UnselectSection ${SECTION}
  ${EndIf}
!macroend

!macro BundleLabel X Y WIDTH HEIGHT TEXT
  ${NSD_CreateLabel} ${X} ${Y} ${WIDTH} ${HEIGHT} "${TEXT}"
  Pop $0
  SetCtlColors $0 425573 transparent
!macroend

Function ComponentsPage
  !insertmacro MUI_HEADER_TEXT "Выберите компоненты" "Что этот компьютер будет делать в Beam?"
  nsDialogs::Create 1018
  Pop $0
  ${If} $0 == error
    Abort
  ${EndIf}

  ${NSD_CreateGroupBox} 0 0 49% 111u "Принимать подключения"
  Pop $0
  ${NSD_CreateGroupBox} 51% 0 48% 111u "Подключаться"
  Pop $0
  !insertmacro BundleCheck $ChooseServer 3% 12u 43% "Сервер Beam" ${SecServer}
  !insertmacro BundleLabel 3% 28u 43% 21u "Другие устройства смогут подключаться к этому ПК."
  !insertmacro BundleCheck $ChooseAutostart 3% 50u 43% "Запуск с Windows" ${SecAutostart}
  !insertmacro BundleCheck $ChooseGamepad 3% 64u 43% "Драйвер геймпадов" ${SecGamepad}
  !insertmacro BundleCheck $ChooseDisplay 3% 78u 43% "Виртуальный экран" ${SecVirtual}
  !insertmacro BundleCheck $ChooseServerConnect 3% 92u 43% "Подключения по Beam ID" ${SecEasyTier}

  !insertmacro BundleCheck $ChooseClient 54% 12u 43% "Клиент Beam" ${SecClient}
  !insertmacro BundleLabel 54% 28u 43% 21u "Работайте и играйте на других компьютерах."
  !insertmacro BundleCheck $ChooseClientConnect 54% 50u 43% "Вход по Beam ID" ${SecClientId}
  !insertmacro BundleLabel 54% 68u 43% 34u "Beam Connect добавляет подключение через интернет по Beam ID."

  ${NSD_OnClick} $ChooseServer ComponentsChanged
  ${NSD_OnClick} $ChooseClient ComponentsChanged
  Call SyncComponentOptions
  nsDialogs::Show
FunctionEnd

Function ComponentsChanged
  Pop $0
  Call SyncComponentOptions
FunctionEnd

Function SyncComponentOptions
  ${NSD_GetState} $ChooseServer $1
  ${NSD_GetState} $ChooseClient $2
  EnableWindow $ChooseAutostart $1
  EnableWindow $ChooseGamepad $1
  EnableWindow $ChooseDisplay $1
  EnableWindow $ChooseServerConnect $1
  EnableWindow $ChooseClientConnect $2
  IntOp $3 $1 | $2
  GetDlgItem $4 $HWNDPARENT 1
  EnableWindow $4 $3
FunctionEnd

Function ComponentsLeave
  ${NSD_GetState} $ChooseServer $1
  ${NSD_GetState} $ChooseClient $2
  ${If} $1 == ${BST_UNCHECKED}
  ${AndIf} $2 == ${BST_UNCHECKED}
    Abort
  ${EndIf}
  ${If} $1 == ${BST_CHECKED}
    !insertmacro SelectSection ${SecServer}
  ${Else}
    !insertmacro UnselectSection ${SecServer}
  ${EndIf}
  ${If} $2 == ${BST_CHECKED}
    !insertmacro SelectSection ${SecClient}
  ${Else}
    !insertmacro UnselectSection ${SecClient}
  ${EndIf}
  !insertmacro BundleStore $ChooseAutostart ${SecAutostart} ${SecServer}
  !insertmacro BundleStore $ChooseGamepad ${SecGamepad} ${SecServer}
  !insertmacro BundleStore $ChooseDisplay ${SecVirtual} ${SecServer}
  !insertmacro BundleStore $ChooseServerConnect ${SecEasyTier} ${SecServer}
  !insertmacro BundleStore $ChooseClientConnect ${SecClientId} ${SecClient}
FunctionEnd
