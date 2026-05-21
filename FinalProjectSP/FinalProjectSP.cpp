#define _CRT_SECURE_NO_WARNINGS
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#define _CRT_NON_CONFORMING_WCSTOK
#include <windows.h>
#include <wchar.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <malloc.h>
#include <string>
#include <vector>
#include <algorithm>

using namespace std;

// ======================== Глобальные константы ========================
constexpr auto MAX_CLIENTS = 1337;
constexpr auto BUF_SIZE = 1337;          // размер буфера в wchar_t
constexpr auto PIPE_NAME = L"\\\\.\\pipe\\Мессенджер_Борис";
constexpr auto LOG_FILE = L"history.log";
constexpr auto SERVER_FILES_DIR = L".\\"; // каталог для файлов сервера

// ======================== Вспомогательные функции ========================
// Удаляет символы перевода строки (\r, \n) в конце строки
void trim_newline(wchar_t* str) {
    size_t len = wcslen(str);
    while (len > 0 && (str[len - 1] == L'\n' || str[len - 1] == L'\r'))
        str[--len] = L'\0';
}

// Безопасное форматирование строки в буфер
void format_msg(wchar_t* buf, size_t size, const wchar_t* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    _vsnwprintf(buf, size, fmt, args);
    va_end(args);
    buf[size - 1] = L'\0';
}

// ======================== Класс для потокобезопасного списка клиентов ========================
class ClientList {
    HANDLE handles[MAX_CLIENTS];
    CRITICAL_SECTION cs;
public:
    ClientList() {
        memset(handles, 0, sizeof(handles));
        InitializeCriticalSection(&cs);
    }
    ~ClientList() { DeleteCriticalSection(&cs); }
    void Add(HANDLE h) {
        EnterCriticalSection(&cs);
        for (auto& handle : handles) {
            if (handle == NULL) {
                handle = h;
                break;
            }
        }
        LeaveCriticalSection(&cs);
    }
    void Remove(HANDLE h) {
        EnterCriticalSection(&cs);
        for (auto& handle : handles) {
            if (handle == h) {
                CloseHandle(h);
                handle = NULL;
                break;
            }
        }
        LeaveCriticalSection(&cs);
    }
    void Broadcast(const wchar_t* msg, DWORD msg_len, HANDLE exclude = NULL) {
        EnterCriticalSection(&cs);
        for (auto handle : handles) {
            if (handle != NULL && handle != exclude) {
                DWORD written;
                WriteFile(handle, msg, msg_len, &written, NULL);
            }
        }
        LeaveCriticalSection(&cs);
    }
};

// ======================== Серверная часть ========================
HANDLE create_server_pipe() {
    SECURITY_DESCRIPTOR sd;
    InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
    SetSecurityDescriptorDacl(&sd, TRUE, NULL, FALSE);

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(SECURITY_ATTRIBUTES);
    sa.bInheritHandle = FALSE;
    sa.lpSecurityDescriptor = &sd;

    return CreateNamedPipeW(
        PIPE_NAME,
        PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
        PIPE_UNLIMITED_INSTANCES,
        BUF_SIZE * sizeof(wchar_t),
        BUF_SIZE * sizeof(wchar_t),
        1000, // таймаут
        &sa
    );
}

// Логирование сообщения в файл истории
void log_to_history(const wchar_t* msg) {
    FILE* f = _wfopen(LOG_FILE, L"a, ccs=UTF-8");
    if (f) {
        fwprintf(f, L"%s\n", msg);
        fclose(f);
    }
}

// Обработчик клиента в отдельном потоке
DWORD WINAPI client_thread_proc(LPVOID param) {
    HANDLE hPipe = (HANDLE)param;
    ClientList* clients = (ClientList*)((LPVOID*)param)[1]; // передадим два параметра
    // проще переделать: передавать структуру. Позже исправим.
    // Пока так: в main сервер передаст через глобальные переменные.
    // Изменим подход: используем глобальную ClientList для сервера.
    // ... (см. полную реализацию ниже)
    return 0;
}

// ======================== Клиентская часть ========================
vector<HANDLE> server_pipes;      // все подключения
CRITICAL_SECTION pipes_cs;

// Поток чтения от одного сервера
DWORD WINAPI client_reader(LPVOID param) {
    HANDLE hPipe = (HANDLE)param;
    wchar_t buf[BUF_SIZE];
    DWORD read;
    while (true) {
        BOOL ok = ReadFile(hPipe, buf, sizeof(buf), &read, NULL);
        if (!ok || read == 0) {
            if (GetLastError() == ERROR_BROKEN_PIPE) {
                wprintf(L"\n[Соединение с сервером потеряно]\n");
            }
            break;
        }
        buf[read / sizeof(wchar_t)] = L'\0'; // нуль-терминатор
        // Проверяем, не файл ли это
        if (wcsncmp(buf, L"***", 3) == 0) {
            // формат: ***имя_файла\nсодержимое
            wchar_t* name_end = wcschr(buf + 3, L'\n');
            if (name_end) {
                *name_end = L'\0';
                wchar_t* filename = buf + 3;
                wchar_t* content = name_end + 1;
                // Сохраняем в текущую директорию клиента
                FILE* f = _wfopen(filename, L"w, ccs=UTF-8");
                if (f) {
                    fwprintf(f, L"%s", content);
                    fclose(f);
                    wprintf(L"\n[Файл \"%s\" получен и сохранён]\n", filename);
                }
                else {
                    wprintf(L"\n[Ошибка сохранения файла \"%s\"]\n", filename);
                }
            }
        }
        else {
            wprintf(L"%s\n", buf); // обычное сообщение
        }
    }
    // Удаляем себя из глобального списка
    EnterCriticalSection(&pipes_cs);
    auto it = find(server_pipes.begin(), server_pipes.end(), hPipe);
    if (it != server_pipes.end()) server_pipes.erase(it);
    LeaveCriticalSection(&pipes_cs);
    CloseHandle(hPipe);
    return 0;
}

// ======================== Главная точка входа ========================
int wmain(int argc, wchar_t* argv[]) {
    _setmode(_fileno(stdout), _O_U16TEXT);
    _setmode(_fileno(stdin), _O_U16TEXT);

    // Определяем режим работы
    bool runAsServer = false;
    if (argc > 1 && _wcsicmp(argv[1], L"server") == 0)
        runAsServer = true;

    if (runAsServer) {
        // ==================== СЕРВЕР ====================
        wprintf(L"Запуск сервера...\n");
        ClientList clients;
        // Поток клиента будет использовать глобальный clients, но мы передадим его через параметр
        // Создадим массив для дескрипторов потоков
        HANDLE hClientPipe = NULL;
        while (true) {
            hClientPipe = create_server_pipe();
            if (hClientPipe == INVALID_HANDLE_VALUE) {
                wprintf(L"Ошибка создания канала: %u\n", GetLastError());
                return 1;
            }
            wprintf(L"Ожидание подключений...\n");
            if (ConnectNamedPipe(hClientPipe, NULL) != FALSE ||
                GetLastError() == ERROR_PIPE_CONNECTED) {
                wprintf(L"Клиент подключён.\n");
                // Устанавливаем режим ожидания
                DWORD mode = PIPE_READMODE_MESSAGE | PIPE_WAIT;
                SetNamedPipeHandleState(hClientPipe, &mode, NULL, NULL);

                // Добавляем в список
                clients.Add(hClientPipe);

                // Создаём поток для этого клиента
                struct ThreadParam {
                    HANDLE pipe;
                    ClientList* pClients;
                } *param = new ThreadParam{ hClientPipe, &clients };
                HANDLE hThread = CreateThread(NULL, 0, [](LPVOID p) -> DWORD {
                    ThreadParam* tp = (ThreadParam*)p;
                    HANDLE pipe = tp->pipe;
                    ClientList* clients = tp->pClients;
                    delete tp;

                    wchar_t buf[BUF_SIZE];
                    DWORD read;
                    while (true) {
                        BOOL ok = ReadFile(pipe, buf, sizeof(buf), &read, NULL);
                        if (!ok || read == 0) {
                            if (GetLastError() == ERROR_BROKEN_PIPE) {
                                wprintf(L"Клиент отключился.\n");
                            }
                            break;
                        }
                        buf[read / sizeof(wchar_t)] = L'\0';
                        wprintf(L"Получено: %s\n", buf);

                        // Обработка команд
                        if (wcsncmp(buf, L"exit", 4) == 0) {
                            wprintf(L"Клиент прислал exit.\n");
                            break;
                        }
                        else if (wcsncmp(buf, L"/recv ", 6) == 0) {
                            wchar_t filename[BUF_SIZE];
                            wcscpy(filename, buf + 6);
                            trim_newline(filename);
                            // Читаем файл с диска сервера
                            wchar_t filepath[MAX_PATH];
                            _snwprintf(filepath, MAX_PATH, L"%s%s", SERVER_FILES_DIR, filename);
                            HANDLE hFile = CreateFileW(filepath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                            if (hFile == INVALID_HANDLE_VALUE) {
                                wchar_t err[BUF_SIZE];
                                format_msg(err, BUF_SIZE, L"Ошибка открытия файла \"%s\"\n", filename);
                                WriteFile(pipe, err, (DWORD)(wcslen(err) * sizeof(wchar_t)), &read, NULL);
                            }
                            else {
                                DWORD fileSize = GetFileSize(hFile, NULL);
                                if (fileSize > (BUF_SIZE - 10) * sizeof(wchar_t)) {
                                    wchar_t err[] = L"Файл слишком большой для передачи.\n";
                                    WriteFile(pipe, err, (DWORD)(wcslen(err) * sizeof(wchar_t)), &read, NULL);
                                }
                                else {
                                    wchar_t* content = (wchar_t*)malloc(fileSize + sizeof(wchar_t));
                                    DWORD bytesRead;
                                    ReadFile(hFile, content, fileSize, &bytesRead, NULL);
                                    content[bytesRead / sizeof(wchar_t)] = L'\0';
                                    // Формируем сообщение ***имя_файла\nсодержимое
                                    wchar_t sendBuf[BUF_SIZE];
                                    _snwprintf(sendBuf, BUF_SIZE, L"***%s\n%s", filename, content);
                                    WriteFile(pipe, sendBuf, (DWORD)(wcslen(sendBuf) * sizeof(wchar_t)), &read, NULL);
                                    free(content);
                                }
                                CloseHandle(hFile);
                            }
                        }
                        else if (wcsncmp(buf, L"/send ", 6) == 0) {
                            // Клиент хочет отправить файл, но протокол: после команды он сразу шлёт ***...
                            // В нашей реализации клиент пошлёт /send имя, а затем отдельным сообщением файл.
                            // Поэтому здесь просто игнорируем или готовимся. Упростим: сервер ждёт отдельное сообщение с ***
                            // Ничего не делаем.
                        }
                        else if (wcsncmp(buf, L"/spaces ", 8) == 0) {
                            wchar_t filename[BUF_SIZE];
                            wcscpy(filename, buf + 8);
                            trim_newline(filename);
                            wchar_t filepath[MAX_PATH];
                            _snwprintf(filepath, MAX_PATH, L"%s%s", SERVER_FILES_DIR, filename);
                            FILE* f = _wfopen(filepath, L"r, ccs=UTF-8");
                            if (!f) {
                                wchar_t err[BUF_SIZE];
                                format_msg(err, BUF_SIZE, L"Ошибка открытия файла \"%s\"\n", filename);
                                WriteFile(pipe, err, (DWORD)(wcslen(err) * sizeof(wchar_t)), &read, NULL);
                            }
                            else {
                                int spaces = 0;
                                wint_t c;
                                while ((c = fgetwc(f)) != WEOF) {
                                    if (c == L' ') spaces++;
                                }
                                fclose(f);
                                wchar_t answer[BUF_SIZE];
                                format_msg(answer, BUF_SIZE, L"Количество пробелов в файле \"%s\": %d\n", filename, spaces);
                                WriteFile(pipe, answer, (DWORD)(wcslen(answer) * sizeof(wchar_t)), &read, NULL);
                            }
                        }
                        else if (wcsncmp(buf, L"/history", 8) == 0) {
                            // Отправляем файл истории
                            HANDLE hFile = CreateFileW(LOG_FILE, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                            if (hFile == INVALID_HANDLE_VALUE) {
                                wchar_t err[] = L"История пуста или файл не найден.\n";
                                WriteFile(pipe, err, (DWORD)(wcslen(err) * sizeof(wchar_t)), &read, NULL);
                            }
                            else {
                                DWORD fileSize = GetFileSize(hFile, NULL);
                                if (fileSize > (BUF_SIZE - 20) * sizeof(wchar_t)) {
                                    wchar_t err[] = L"Файл истории слишком большой.\n";
                                    WriteFile(pipe, err, (DWORD)(wcslen(err) * sizeof(wchar_t)), &read, NULL);
                                }
                                else {
                                    wchar_t* content = (wchar_t*)malloc(fileSize + sizeof(wchar_t));
                                    DWORD bytesRead;
                                    ReadFile(hFile, content, fileSize, &bytesRead, NULL);
                                    content[bytesRead / sizeof(wchar_t)] = L'\0';
                                    wchar_t sendBuf[BUF_SIZE];
                                    _snwprintf(sendBuf, BUF_SIZE, L"***history.log\n%s", content);
                                    WriteFile(pipe, sendBuf, (DWORD)(wcslen(sendBuf) * sizeof(wchar_t)), &read, NULL);
                                    free(content);
                                }
                                CloseHandle(hFile);
                            }
                        }
                        else {
                            // Обычное сообщение: рассылаем всем и логируем
                            wprintf(L"Рассылка: %s\n", buf);
                            clients->Broadcast(buf, read, pipe);
                            log_to_history(buf);
                        }
                    }
                    clients->Remove(pipe);
                    return 0;
                    }, param, 0, NULL);
                if (hThread) CloseHandle(hThread);
            }
            else {
                CloseHandle(hClientPipe);
            }
        }
    }
    else {
        // ==================== КЛИЕНТ ====================
        wprintf(L"Запуск клиента.\n");
        // Ввод имени пользователя
        wchar_t username[BUF_SIZE];
        wprintf(L"Ваше имя: ");
        fgetws(username, BUF_SIZE, stdin);
        trim_newline(username);

        // Ввод адресов серверов (через пробел или по одному)
        wprintf(L"Введите адреса серверов (например, \\\\host\\pipe\\имя_канала) через пробел:\n");
        wchar_t servers_input[2048];
        fgetws(servers_input, 2048, stdin);
        // Разбиваем строку на токены (разделитель пробел)
        vector<wstring> server_addrs;
        wchar_t* token = wcstok(servers_input, L" \r\n");
        while (token != NULL) {
            server_addrs.push_back(wstring(token));
            token = wcstok(NULL, L" \r\n");
        }

        if (server_addrs.empty()) {
            wprintf(L"Не указано ни одного сервера.\n");
            return 1;
        }

        InitializeCriticalSection(&pipes_cs);
        // Подключаемся ко всем серверам
        for (auto& addr : server_addrs) {
            HANDLE hPipe = CreateFileW(
                addr.c_str(),
                GENERIC_READ | GENERIC_WRITE,
                0, NULL, OPEN_EXISTING, 0, NULL);
            if (hPipe == INVALID_HANDLE_VALUE) {
                wprintf(L"Не удалось подключиться к %s, ошибка %u\n", addr.c_str(), GetLastError());
                continue;
            }
            DWORD mode = PIPE_READMODE_MESSAGE | PIPE_WAIT;
            SetNamedPipeHandleState(hPipe, &mode, NULL, NULL);
            EnterCriticalSection(&pipes_cs);
            server_pipes.push_back(hPipe);
            LeaveCriticalSection(&pipes_cs);
            // Создаём поток чтения
            CreateThread(NULL, 0, client_reader, hPipe, 0, NULL);
            wprintf(L"Подключено к %s\n", addr.c_str());
        }

        if (server_pipes.empty()) {
            wprintf(L"Нет активных подключений. Выход.\n");
            return 1;
        }

        // Главный цикл отправки сообщений
        wprintf(L"Вводите сообщения. 'exit' для выхода.\n");
        while (true) {
            wchar_t line[BUF_SIZE];
            fgetws(line, BUF_SIZE, stdin);
            trim_newline(line);
            if (wcscmp(line, L"exit") == 0) {
                // Отправляем всем команду exit и закрываем каналы
                wchar_t exitMsg[] = L"exit";
                EnterCriticalSection(&pipes_cs);
                for (auto h : server_pipes) {
                    DWORD written;
                    WriteFile(h, exitMsg, (DWORD)(wcslen(exitMsg) * sizeof(wchar_t)), &written, NULL);
                    // Дадим время на обработку, затем закроем
                    FlushFileBuffers(h);
                    DisconnectNamedPipe(h);
                    CloseHandle(h);
                }
                server_pipes.clear();
                LeaveCriticalSection(&pipes_cs);
                break;
            }
            // Если команда отправки файла
            if (wcsncmp(line, L"/send ", 6) == 0) {
                wchar_t filename[BUF_SIZE];
                wcscpy(filename, line + 6);
                trim_newline(filename);
                // Читаем локальный файл
                HANDLE hFile = CreateFileW(filename, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                if (hFile == INVALID_HANDLE_VALUE) {
                    wprintf(L"Не удалось открыть файл \"%s\"\n", filename);
                    continue;
                }
                DWORD fileSize = GetFileSize(hFile, NULL);
                if (fileSize > (BUF_SIZE - 10) * sizeof(wchar_t)) {
                    wprintf(L"Файл слишком большой.\n");
                    CloseHandle(hFile);
                    continue;
                }
                wchar_t* content = (wchar_t*)malloc(fileSize + sizeof(wchar_t));
                DWORD bytesRead;
                ReadFile(hFile, content, fileSize, &bytesRead, NULL);
                content[bytesRead / sizeof(wchar_t)] = L'\0';
                CloseHandle(hFile);
                // Формируем пакет ***имя\nсодержимое
                wchar_t sendBuf[BUF_SIZE];
                _snwprintf(sendBuf, BUF_SIZE, L"***%s\n%s", filename, content);
                free(content);
                // Отправляем всем серверам
                EnterCriticalSection(&pipes_cs);
                for (auto h : server_pipes) {
                    DWORD written;
                    WriteFile(h, sendBuf, (DWORD)(wcslen(sendBuf) * sizeof(wchar_t)), &written, NULL);
                }
                LeaveCriticalSection(&pipes_cs);
                wprintf(L"Файл \"%s\" отправлен.\n", filename);
                continue;
            }
            // Обычное сообщение: форматируем <имя> сообщение и шлём всем
            wchar_t msg[BUF_SIZE];
            _snwprintf(msg, BUF_SIZE, L"<%s> %s", username, line);
            EnterCriticalSection(&pipes_cs);
            for (auto h : server_pipes) {
                DWORD written;
                WriteFile(h, msg, (DWORD)(wcslen(msg) * sizeof(wchar_t)), &written, NULL);
            }
            LeaveCriticalSection(&pipes_cs);
        }
        DeleteCriticalSection(&pipes_cs);
        wprintf(L"Клиент завершил работу.\n");
    }
    return 0;
}