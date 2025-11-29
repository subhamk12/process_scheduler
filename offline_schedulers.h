#ifndef OFFLINE_SCHEDULERS_H
#define OFFLINE_SCHEDULERS_H

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/wait.h>
#include <signal.h>
#include <sys/time.h>
#include <stdbool.h>
#include <fcntl.h>
#include <string.h>
#include <stdint.h>

typedef struct {
    const char *command;
    bool started; 
    bool finished;
    bool error;
    uint64_t start_time;
    uint64_t completion_time;
    uint64_t turnaround_time;
    uint64_t waiting_time;
    uint64_t response_time;
    int process_id;
    uint64_t accumulated_burst; 
} Process;

uint64_t current_time(uint64_t start_time);
void write_metrics_to_csv(const Process *p, const char *scheduler_acronym);

void FCFS(Process p[], int n);
void RR(Process p[], int n, int quantum);
void MultiLevelFeedbackQueue(Process p[], int n, int quantum0, int quantum1, int quantum2, int boostTime);


uint64_t current_time(uint64_t start_time)
{
    struct timeval time;
    gettimeofday(&time, NULL);
    uint64_t current_ms = (uint64_t)time.tv_sec * 1000 + time.tv_usec / 1000;
    if (current_ms < start_time) {
        return 0; 
    }
    return current_ms - start_time;
}

void write_metrics_to_csv(const Process *p, const char *scheduler_acronym) {
    char filename[100];
    snprintf(filename, sizeof(filename), "result_offline_%s.csv", scheduler_acronym);
    
    FILE *fp = fopen(filename, "a");
    if (fp == NULL) {
        perror("Error opening CSV file");
        return;
    }

    const char *finished_str = p->finished ? "Yes" : "No";
    const char *error_str = p->error ? "Yes" : "No";


    uint64_t completion_time = p->error ? 0 : p->completion_time;
    uint64_t turnaround_time = p->error ? 0 : p->turnaround_time;
    uint64_t waiting_time = p->error ? 0 : p->waiting_time;
    uint64_t response_time = p->error ? 0 : p->response_time;

    fprintf(fp, "%s,%s,%s,%llu,%llu,%llu,%llu\n",
            p->command,
            finished_str,
            error_str,
            (unsigned long long)completion_time,
            (unsigned long long)turnaround_time,
            (unsigned long long)waiting_time,
            (unsigned long long)response_time);

    fclose(fp);
}


void FCFS(Process p[], int n) {
    uint64_t start = current_time(0);
    for (int i = 0; i < n; i++) {
        uint64_t st = current_time(0) - start;
        p[i].response_time = st;
        p[i].start_time = st;
        pid_t pid = fork();
        if (pid == 0) {
            int fd = open("/dev/null", O_WRONLY);
            if (fd != -1) {
                dup2(fd, STDERR_FILENO);
                close(fd);
            }
            execl("/bin/sh", "sh", "-c", p[i].command, NULL);
            exit(127); 
        } else if (pid > 0) {
            int status;
            waitpid(pid, &status, 0);
            uint64_t end = current_time(0) - start;
            if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
                p[i].finished = true;
                p[i].error = false;
            } else {
                p[i].finished = true;
                p[i].error = true;
            }
            
            uint64_t actual_burst = end - st;
            p[i].completion_time = end;
            p[i].turnaround_time = end;
            p[i].waiting_time = p[i].turnaround_time - actual_burst;
            p[i].accumulated_burst = actual_burst;

            printf("%s|%llu|%llu\n", p[i].command,
                   (unsigned long long)st,
                   (unsigned long long)end);
                   
            // Write metrics to CSV upon termination
            write_metrics_to_csv(&p[i], "FCFS");
        } else {
            p[i].error = true;
        }
    }
}


void RR(Process p[], int n, int quantum) {
    uint64_t start = current_time(0);
    pid_t pids[n];
    bool completed[n];
    
    for (int i = 0; i < n; i++) {
        completed[i] = false;
        p[i].accumulated_burst = 0;
        p[i].started = false;

        pid_t pid = fork();
        if (pid == 0) {
            execl("/bin/sh", "sh", "-c", p[i].command, NULL);
            exit(127); 
        } else if (pid > 0) {
            pids[i] = pid;
            kill(pids[i], SIGSTOP); 
        } else {
            p[i].error = true;
            completed[i] = true;
        }
    }

    bool allDone = false;
    while (!allDone) {
        allDone = true;
        for (int i = 0; i < n; i++) {
            if (completed[i]) continue;
            allDone = false; 

            uint64_t st_slice = current_time(0) - start;

            if (!p[i].started) {
                p[i].response_time = st_slice;
                p[i].started = true;
            }

            kill(pids[i], SIGCONT);
            uint64_t run_start_time = current_time(0); 
            usleep(quantum * 1000); 
            kill(pids[i], SIGSTOP); 
            uint64_t run_end_time = current_time(0); 
            
            int status;
            pid_t result = waitpid(pids[i], &status, WNOHANG | WUNTRACED);
            uint64_t actual_run_time = run_end_time - run_start_time;
            p[i].accumulated_burst += actual_run_time;

            uint64_t end_slice = current_time(0) - start;
            
            // output on terminal - pipe separated
            printf("%s|%llu|%llu\n", p[i].command,
                   (unsigned long long)st_slice,
                   (unsigned long long)end_slice);

            if (result == pids[i] && (WIFEXITED(status) || WIFSIGNALED(status))) {
                completed[i] = true;
                
                if (WIFEXITED(status) && WEXITSTATUS(status) == 0){
                    p[i].error = false;
                }
                else{
                    p[i].error = true;
                }

                p[i].finished = true;
                p[i].completion_time = end_slice;
                p[i].turnaround_time = end_slice;
                p[i].waiting_time = p[i].turnaround_time - p[i].accumulated_burst;
                
                write_metrics_to_csv(&p[i], "RR");
            }
        }
    }
    
    for (int i = 0; i < n; i++) {
        if (pids[i] > 0) {
            waitpid(pids[i], NULL, 0); 
        }
    }
}


void MultiLevelFeedbackQueue(Process p[], int n, int quantum0, int quantum1, int quantum2, int boostTime) {
    uint64_t start = current_time(0);
    pid_t pids[n];
    int queue_level[n];
    bool completed[n];
    uint64_t lastBoost = start;

    for (int i = 0; i < n; i++) {
        completed[i] = false;
        queue_level[i] = 0;
        p[i].accumulated_burst = 0; 
        p[i].started = false; 
        pid_t pid = fork();
        if (pid == 0) {
            execl("/bin/sh", "sh", "-c", p[i].command, NULL);
            exit(127);
        } else if (pid > 0) {
            pids[i] = pid;
            kill(pids[i], SIGSTOP);
        } else {
            p[i].error = true;
            completed[i] = true;
        }
    }

    bool allDone = false;
    while (!allDone) {
        allDone = true;
        uint64_t now = current_time(0);
        if (now - lastBoost >= boostTime) {
            for (int i = 0; i < n; i++) {
                if (!completed[i]) queue_level[i] = 0; 
            }
            lastBoost = now;
        }
        for (int level = 0; level < 3; level++) {
            for (int i = 0; i < n; i++) {
                if (completed[i] || queue_level[i] != level) continue;
                allDone = false;

                uint64_t st_slice = current_time(0) - start;
                if (!p[i].started) {
                    p[i].response_time = st_slice;
                    p[i].started = true;
                }

                int quantum = (level == 0) ? quantum0 :
                              (level == 1) ? quantum1 : quantum2;

                kill(pids[i], SIGCONT);
                uint64_t run_start_time = current_time(0);
                usleep(quantum * 1000);
                
                kill(pids[i], SIGSTOP);
                uint64_t run_end_time = current_time(0);
                
                int status;
                pid_t res = waitpid(pids[i], &status, WNOHANG | WUNTRACED);
                uint64_t actual_run_time = run_end_time - run_start_time;
                p[i].accumulated_burst += actual_run_time;

                uint64_t end_slice = current_time(0) - start;
                
                printf("%s|%llu|%llu\n", p[i].command,
                       (unsigned long long)st_slice,
                       (unsigned long long)end_slice);

                if (res == pids[i] && (WIFEXITED(status) || WIFSIGNALED(status))) {
                    completed[i] = true;
                    if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
                        p[i].error = false;
                    else
                        p[i].error = true;
                    
                    p[i].finished = true;
                    p[i].completion_time = end_slice;
                    p[i].turnaround_time = end_slice;
                    p[i].waiting_time = p[i].turnaround_time - p[i].accumulated_burst;

                    write_metrics_to_csv(&p[i], "MLFQ");
                } else {
                    // Process was preempted: demote
                    if (queue_level[i] < 2) queue_level[i]++;
                }
            }
        }
    }

    for (int i = 0; i < n; i++) {
        if (pids[i] > 0) {
            waitpid(pids[i], NULL, 0); 
        }
    }
}

#endif // OFFLINE_SCHEDULERS_H