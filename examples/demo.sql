CREATE DATABASE demo;
USE demo;
CREATE TABLE departments (
    id BIGINT PRIMARY KEY,
    name VARCHAR(50) NOT NULL UNIQUE
);
CREATE TABLE employees (
    id BIGINT PRIMARY KEY,
    department_id BIGINT REFERENCES departments(id),
    name VARCHAR(50) NOT NULL,
    salary DOUBLE,
    active BOOLEAN
);
INSERT INTO departments VALUES (1, 'Engineering'), (2, 'Design'), (3, 'Research');
INSERT INTO employees VALUES
    (1, 1, 'Alice', 12000, TRUE),
    (2, 1, 'Bob', 9500, TRUE),
    (3, 2, 'Cara', 10500, FALSE);
CREATE INDEX idx_employees_name ON employees(name);
SELECT d.name, COUNT(e.id) AS employee_count, AVG(e.salary) AS average_salary
FROM departments AS d
LEFT JOIN employees AS e ON d.id = e.department_id
GROUP BY d.name
HAVING COUNT(e.id) >= 0
ORDER BY d.name;
BEGIN;
UPDATE employees SET salary = salary + 500 WHERE id = 1;
ROLLBACK;
SELECT id, name, salary FROM employees WHERE id = 1;
